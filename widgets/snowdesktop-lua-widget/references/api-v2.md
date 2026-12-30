# SnowDesktop Lua 组件 API v2

本文档描述当前宿主已经实现并放入 API v2 沙箱的接口。清单中保留的权限名或
路线图能力不代表组件已经可以调用它们。可在运行时使用
`widget.apiInfo()`、`widget.hasFeature(id)` 和 `system.capabilities()` 探测能力。
作者工具的 `snowwidget capabilities` 协议 v2 将可执行契约明确列为
`executableSchemaVersions:[2]` / `executableApiVersions:[2]`。宿主、校验、预览和打包
只接受 schema/API v2。

PowerShell 中按 [工具路径设置](../SKILL.md#use-the-bundled-tools) 解析 `$SnowWidget`。
下文的 `snowwidget` 命令均通过 `& $SnowWidget` 调用。

编辑器类型定义位于 `library/snowdesktop-v2.lua`，其函数签名是本文档的配套
机器可读契约。

运行 `snowwidget api-contract` 可获得当前沙箱完整的宿主 Lua 函数目录。导出按库列出
`qualifiedName`、`sinceApi`、`untilApi` 和函数级 `requiredPermission`，同时给出沙箱中
允许使用的 Lua 标准库与宿主库集合。桌面运行时和该命令由同一个注册清单生成；作者工具应先
用它确定函数及版本是否存在，再使用 `library/snowdesktop-v2.lua` 获取参数与返回值类型。

运行 `snowwidget lint <组件目录>` 可在启动组件前先调用 Lua 编译器检查语法，再静态检查源码。
它从同一宿主 API、系统
能力和视图节点目录识别不存在或版本不匹配的调用，核对字面量 `data.subscribe`/`task.start`
能力所需权限是否已经由 manifest 必选或可选声明，并拒绝 API v2 沙箱没有的 `require/os/io/debug/
package/coroutine`。对于使用字面量属性表的声明式节点，它还检查缺失、空或重复的字面量 `key`，
并警告明显的硬编码 `text/label/title/placeholder/alt` 等界面文案。结果是带文件、行号、稳定
问题码和错误/警告计数的 JSON；语法失败使用 `lua.syntax` 并保留编译器行号，动态拼装的调用、
能力名或属性表仍由运行时最终校验。

运行 `snowwidget test <组件目录>` 可执行包内 `tests/` 下的 Lua 测试文件。每个文件必须返回
`{ ["测试名"] = function() ... end }`，函数无返回值/返回 true 即通过，返回 false 或抛错即失败。
每个文件使用独立的 16 MiB Lua 状态和宿主相同的指令/时间上限，只开放基础纯函数、string、
table、math、utf8 以及仅能读取包内 `modules/*.lua` 的 `module.require`；不注册网络、文件、
Shell、系统数据、存储或其他副作用 API。命令输出文件数、用例数、通过/失败数、稳定问题码和
有界错误文本 JSON。它适合纯逻辑与模块测试；完整 view/宿主 mock 场景继续由 preview 工具负责。

运行 `snowwidget preview <组件目录> <输出.png>` 会先复用包校验器，再启动真实 SnowDesktop
预览宿主，以 `WidgetEngine::InitPreview` 注册完整 API v2 沙箱，执行入口、生命周期和 render/view，
通过离屏 D2D/WIC 输出 PNG。它使用隔离的 manifest `previewData.storage` 覆盖层，不写实例持久化
存储；`--storage key=value` 可重复覆盖预览值，`--columns/--rows` 必须落在清单尺寸范围内，
`--dpi` 支持 96–480，`--locale` 选择宿主已安装语言。`--appearance` 可为
`dark/light/glass-dark/glass-light/glass-transparent/acrylic-dark/acrylic-light`；旧参数 `--theme dark/light`
继续作为普通深/浅外观的简写，但不能和 `--appearance` 同时使用。生成最终打包预览时应通过
`--background <图片文件>` 显式选择背景；该图片只参与合成，不会被 `pack` 自动加入组件包。
需要正方形创意工坊图片时，可继续用组件真实的 `--columns/--rows` 渲染透明组件层，并加上
`--canvas-size 512 --padding 48`。宿主会保持组件原始宽高比，将透明层等比放入带内边距的
正方形画布，再把它合成到按 center-cover 裁切的背景上；不会拉伸背景，也不会为了方图改变
组件布局跨度。`--padding` 只在指定 `--canvas-size` 时有效，且必须为画布留下正尺寸内容区。
未指定背景时使用中性的兼容背景。默认 PNG 完全不透明，包含背景、解析后的宿主材质和组件内容。
`--content-only` 输出透明背景的组件前景，省略舞台与宿主表面合成，且不能与 `--background` 同用。
组件自定义材质优先，`followPersonalization` 则回到所选宿主外观。打包、隔离安装和升级验证见
[验证与打包](validation-and-packaging.md#deliver-an-installable-archive)。
`--data-state` 可为 `ready/empty/loading/error/stale/permission-denied`，用于让全部预览数据订阅
返回对应的确定性包络；`empty` 保留 `available=true` 但使用空/零值，`error` 返回
`providerUnavailable`，拒权返回 `permissionDenied`；包络时间戳与 `time.now()` 共用固定预览
时钟，stale 时间固定落在两个请求采样周期之前。以上环境在 Lua `setup()` 前注入，预览
显示器摘要固定标记为 unavailable；accent、无障碍默认值、region、UTC 时区和输入语言也由
所选 locale 的确定性预览环境提供，不读取开发机对应设置。命令返回包含稳定 `stage`、最终像素
尺寸、栅格尺寸、DPI、locale、基础 theme、appearance、dataState 和 background 的 JSON。复制到
SnowDesktop 安装目录外的 CLI 可用 `--host <SnowDesktop.exe>` 或 `SNOWDESKTOP_HOST` 指定宿主。

运行 `snowwidget permissions <组件目录>` 可从宿主同一权限 descriptor、公共函数目录和 system
topic/task 目录生成机器可读报告。每个必选/可选声明包含风险类别、是否需要用户同意以及受该权限
保护的函数、数据或任务；网络段单独列出精确域名、Internet 与 local 范围，并给出与运行时授权
状态使用同一算法的 scope fingerprint。该命令只分析包声明，不读取或修改用户授权。

运行 `snowwidget view-contract` 可获得宿主当前公开的声明式视图 JSON 契约。顶层
`schemaVersion=3` 版本化该导出格式，`apiVersion` 表示组件 API；`nodes`、`properties` 和
`events` 分别登记节点适用属性与逐节点默认值、属性类型/枚举/范围/影响域，以及事件 payload
类别。属性策略为 `closed-world`，每个节点的 `properties` 与 `prohibitedProperties` 明确划分
全部公共属性；未知字段和节点禁止字段都不会被静默忽略。`limits` 直接导出宿主当前使用的
全树、文本、资源、集合与虚拟化额度；`transitions`
登记更新/入退场动画允许字段、基础时长、easing 及预览/宿主有效动画偏好关闭时的静态终点行为；
其中宿主的有效动画偏好与 Lua 返回的系统 `reducedMotion` 不同，见下文“宿主动画偏好”。
`transitions.runtime.reducedMotionSource="host-effective-animation-preference"` 与
`durationScaleSource="host-animation-speed"` 说明这两项宿主呈现策略的来源；既有
`reducedMotion="final-state"` 表示宿主有效策略关闭动画时直接采用终点。这两个字段只作
补充说明，旧宿主可能不返回；它们不改变 Lua 系统状态，也不新增组件 feature、`apiVersion`
或 `minHostVersion` 要求。
每个属性的 `transitionEffects` 进一步标出该字段变化可驱动 visual、transform 或 layout
过渡。`directionality` 固定 auto/ltr/rtl 的解析、start/end 对齐以及声明顺序不随视觉方向反转；
`validation` 则说明未知/禁止/错误值会原子拒绝整棵候选树并保留上一棵成功树。
视图链路错误统一写成 `[code] message`；`diagnosticCodes` 导出稳定的阶段码，例如
`view.parse`、`view.layout` 和 `view.hostControls`。工具可以依赖阶段码分类，但不应依赖后面的
人类可读说明逐字不变。
`preview` 表明预览复用宿主校验和渲染、使用隔离存储覆盖层。作者工具应调用该命令，不要复制
维护另一份节点、属性、动画或额度白名单。

运行 `snowwidget system-contract` 可离线获得与 `system.capabilities()` 同源的系统能力目录。
其中 `functions`、`dataTopics`、`tasks` 分别公开 feature 与权限；同步函数公开有序
`parameters[{name,type,optional}]` 和 `resultType`。数据主题还公开可见/隐藏采样
间隔、空闲释放、风险属性以及对应的 LuaLS `optionsType/valueType`，任务公开可信手势要求、
每实例并发上限和 `argumentsType/resultType`。无参数任务的 `argumentsType` 为 null；类型名均指向
随工具分发的 `library/snowdesktop-v2.lua`，作者工具不应再靠任务名猜测结构。该导出只描述系统能力，
不会读取当前组件的授权状态；实例是否已授权仍应在运行时查询 `system.capabilities(id)`。

## 入口契约

`main.lua` 必须返回 `widget.define({...})` 的结果，并且必须且只能提供
`render` 或 `view`。可选的 `backgroundLayer.render` 与前景回调并存，宿主会把当前上下文和
实例 model 传给这些回调：

```lua
local function setup(context)
    schedule.every("refresh", 60000)
    return { createdOn = context.surface }
end

local function render(context, model)
    draw.text(layout.cu(12), layout.cu(12),
        "Hello from " .. model.createdOn)
end

local function renderBackground(context, model)
    draw.gradientRect(0, 0, layout.width(), layout.height(),
        0x172554, 0x581C87, "diagonalDown")
end

local function dispose(context, model, reason)
    -- Optional. Host resources are released automatically after this returns.
end

local function event(context, model, value)
    if value.kind == "schedule" and value.id == "refresh" then
        state.set("lastRefresh", time.monotonic())
    end
end

return widget.define({
    name = l10n.tr("lua_widget.example.name"),
    setup = setup,
    backgroundLayer = {
        render = renderBackground,
        opacity = 0.85,
        -- Omit blurRadius to inherit glass, or zero without glass.
    },
    render = render,
    event = event,
    dispose = dispose,
})
```

`setup(context)` 最多执行一次，返回值作为实例 model 传给每次 `render(context,
model)`、`panel(context, model)`、`event(context, model, event)` 和最终的 `dispose(context, model,
reason)`。没有 `setup` 时 model 为
`nil`；没有 `dispose` 时宿主仍会自动回收实例资源。`reason` 当前可能是
`unload`、`hotReload` 或 `shutdown`。setup 失败时新 VM 不会替换热重载前的可用
VM。

event 覆盖宿主 surface 级事件：`visibility`、`resize`、`timer`、
`schedule`、`action`、`selection`、`environment`、`settings.changed`、`panel`、`dialog`、`popover`、
`data.change`、`task.complete`，以及共享流程的 `shared.run`、`shared.cancel` 和
`shared.change`。
使用 `render`/即时绘制的 surface 还会收到原始 `pointer` 生命周期事件，其中包含
`action`、`surface`、`x/y`、`button`、`delta`，命中 region 时还包含 `targetKey`。
声明式 `view` surface 不投递这条通用高频事件；作者应在节点 `events.pointer*` 中显式
绑定所需动作，未绑定动作的 hover/pressed 纯视觉状态由宿主直接重绘已提交 scene，
不会同步进入 Lua。schedule 事件包含 `id`、UTC epoch 毫秒 `now`、
`missed` 和 `coalesced`。
region 绑定的 hover、pressed、click、doubleClick、wheel 和菜单选择统一以
`event.kind == "action"` 投递。
探测 `view.pointer.events` 后，声明式节点还可显式观察高频 `pointerMove` 和 `wheel`；
宿主滚动消费 wheel 时仍先更新滚动偏移并投递对应节点动作，动作不能取消滚动。
事件驱动的数据 topic 发生变更时，持有对应订阅的组件收到 `data.change`，其中包含
`topic/revision`；组件可在该事件中重建依赖日期范围等参数的订阅。剪贴板订阅通过
`event.clipboard` 投递该次变更的内容。
声明 `settings.changeEvent` 后，宿主设置界面改变普通值、宿主外观、密码、文件系统句柄或
实体引用时会发送 `settings.changed`。`keys` 是经过排序和去重的完整受影响设置键数组；
`preview=true` 表示设置页正在应用尚未提交的实时预览，直接写入以及预览提交或取消后的
最终事件为 `preview=false`。组件自身调用 `storage.set` 不触发该事件。组件应在该事件中
调整订阅和描述符级视觉参数，不要在 `render` 或 `view` 热路径中创建订阅或修改描述符。
设置页的未提交预览只覆盖读取结果，不写入实例存储。普通 `storage.set/remove` 和事务
仍写入已提交数据；取消预览不会撤销这些正常写入。多个设置页的预览分别管理，提交或
关闭一个页面不会覆盖另一个页面尚未提交的值。

`menu(context, model, request)` 同时用于即时绘制 region 和声明式节点的独立右键菜单。
宿主在菜单打开时冻结该次 `ui.menu(...)` 描述；同一组件运行时内的普通重绘不会使已打开菜单的
选择失效。组件重载、销毁或目标稳定 key 消失后，宿主会丢弃旧菜单选择。有效的菜单选择以
`source == "contextMenu"` 和 `trustedGesture == true` 投递，因此可以在对应 action 处理中启动
要求可信手势的 task。
不要定义已移除的全局回调；入口必须返回 v2 描述符。

## 已实现能力

### 基础 feature 探测索引

以下基础能力也有稳定 feature ID，组件需要按版本降级时应使用
`widget.hasFeature(id)` 或 `system.capabilities(id)`，不要通过函数是否为 `nil` 猜测宿主版本：

- `system.environment`：`system.info/capabilities`；`time.basic`：`time.now/monotonic`；
  `time.calendar`：`time.parts/format/add/compare`；
- `layout.relativeUnits`：与声明式 View Tree 根内容框同坐标系的
  `layout.contentWidth/contentHeight/vw/vh/vmin/vmax`，以及
  `widget.context().layoutSize`；
- `layout.referencePixels`：`layout.rpx` 按 manifest `defaultSize` 的标准短边
  将设计坐标线性缩放到当前内容短边；
- `layout.referenceAxes`：`layout.rpxX/rpxY` 分别按 manifest `defaultSize`
  的标准内容宽、高缩放设计坐标；
- `ui.semanticMetrics.rowUnit`：`ui.metrics()` 仅返回
  `layoutRowHeight`，表示输入框、普通按钮或单行条目的可见内容高度，不包含外边距和行间距；
  组件按固定比例自行派生字体、间距、图标和描边，一至两行使用页面基准，更高组件只随
  纵向跨度缓慢增长，横向跨度不影响；
- `settings.changeEvent`：宿主设置界面改变已声明设置或宿主外观后发送结构化
  `settings.changed` 生命周期事件；
- `draw.imageRegion`：按源像素矩形绘制图集或图片局部。
- `draw.gradientRect.stops`：`draw.gradientRect` 支持多色标调用形式。
- `resource.image.rgba`：创建和更新当前实例的 RGBA 位图。
- `draw.imageFit.roundedClip`：允许即时绘制的 `draw.imageFit` 通过可选
  `cornerRadius` 对目标矩形执行抗锯齿圆角裁切；
- `module.package`：安全包内模块；`resource.package`：包内图片、字体和资源状态；
- `resource.image.lazy`：`resource.image(name, {lazy=true})` 显式延后像素解码；
  句柄仍在加载阶段创建，首次绘制前 `resource.status` 可以返回 `pending`；
- `resource.image.onDemand`：`resource.image(name, {onDemand=true})` 创建包内图片引用，绘制时后台读取并解码，停止使用后释放像素和图片额度；
- `state.transient`：仅存活于当前实例 VM 的瞬态状态；`schedule.visibility`：计划的
  `whenHidden=pause|throttle|continue` 生命周期；
- `slots.mutation.userGesture`：binding/collection 的选择、清除、移除、撤销与重做仍要求
  当前可信用户动作；
- `widget.panel`、`widget.dialog`、`widget.popover`：对应宿主 surface 的打开和关闭能力；
- `widget.panel.options`：允许组件覆盖面板顶栏、内容边距和关闭行为，状态栏面板也支持同一组选项。
- `widget.panel.backgroundPress`：在 `optionalFeatures` 声明后，左键按下面板、对话框或弹出层的宿主标题栏或内容外边距时，对应的 `panel`、`dialog` 或 `popover` 事件会收到 `action="backgroundPress"`。关闭按钮和滚动条不触发该通知。通知不授予可信手势权限。内容区空白仍由组件处理，旧宿主仅支持内容区处理。
  surface 内返回声明式树时还应分别探测 `view.surface.panel/dialog/popover`。
- `widget.bar`：声明状态栏前景及面板，或在 Dock 两端呈现内容。桌面入口沿用 API v2。
- `widget.bar.compactPanel`：栏上弹窗可以小于旧版的固定最小宽高。依赖紧凑尺寸时列入 `requiredFeatures`。兼容旧宿主时列入 `optionalFeatures` 并在声明状态栏尺寸前用 `widget.hasFeature` 探测。
- `widget.statusBar.optionalPanel`：允许声明省略 `panel` 的状态栏条目。
- `widget.statusBar.modeChoice`：允许用 `statusBar.mode="both"` 在桌面拖入状态栏时选择移动或映射。
- `widget.dock.modeChoice`：允许用 `dock.mode="both"` 在桌面拖入 Dock 时选择移动或映射。
- `widget.menuItemVisibility`：作者可用 `ui.menu` 菜单项的 `visibleOn` 声明显示位置。

### `widget`

- `widget.define(definition)`：校验并返回 v2 描述符。`render` 与 `view` 必须二选一，可选
  `backgroundLayer`、`setup`、`panel`、`dialog`、`popover`、`statusBar`、`dock`、`event`、`menu` 和 `dispose`。
  `useCustomStyle=true, lockAppearance=true` 固定为定义声明的宿主外壳样式，忽略已保存的外观覆盖和全局跟随选项。宿主隐藏外观控件并拒绝外观写入，组件自身的声明式设置仍可修改。通过 `widget.appearance.lock` 探测支持。旧宿主沿用普通的自定义样式。
  `backgroundLayer={render,opacity?,blurRadius?}` 要求 feature `widget.backgroundLayer`，只为
  desktop surface 绘制非交互装饰层。它复用现有 `draw.*` 图元和图片句柄，但不能注册
  `interaction.region` 或原生 marquee。宿主将其离屏录制并按圆角裁切，合成顺序为原生
  backdrop、宿主材质色调、组件背景层、亚克力噪点/外轮廓、前景 `view`/`render` 和最终
  边缘高光。组件背景不会被主题色调再次覆盖；其透明像素仍会露出主题材质。`opacity` 默认为 1，
  范围为 0–1；`blurRadius` 显式范围为 0–48，省略时在玻璃开启时继承宿主半径，关闭玻璃时
  为 0。宿主在每次背景绘制前读取这两个合成字段，因此 `settings.changed` 处理期间更新描述符
  会作用于紧随其后的绘制帧。
  `panel` 只在
  `widget.openPanel` 打开的宿主辅助面板中执行，收到的 `context.surface` 为
  `panel`。探测 `view.surface.panel` 后，回调可返回一棵声明式视图；返回 `nil`
  则保留即时绘制。面板中的声明式输入与 `control.textInput/textArea` 均复用宿主
  输入代理和 storage-bound 契约。
  桌面外框可声明 `outline={path=...,fillRule?,fit?,when?}`（feature `widget.outline`）。
  路径沿用 `draw.path` 的 `move`、`line`、`quadratic`、`cubic`、`close` 命令，每段轮廓都以 `close` 闭合。
  最多 256 条命令，坐标和控制点均为有限的 0–1 数值。
  默认 `fit="fill"` 将横纵轴各自缩放到组件外接矩形。`fit="contain"` 等比缩放并居中，适合圆形等需要保持比例的轮廓。
  `fillRule="alternate"`（默认）使用奇偶填充，可用内轮廓镂空。`"winding"` 使用非零环绕，反向轮廓可以镂空。
  可在同一个 path 里声明多个分离的轮廓。宿主材质、背景层、内容、描边、选中态、主体指针命中和作者预览使用同一填充轮廓。
  桌面网格及移动、缩放手柄按矩形分配。`outline` 在实例加载时读取，重载时重新读取；未声明时使用现有圆角面板。
  格式错误会阻止加载；没有可绘制填充的路径使用默认面板。
  支持 `widget.outline.condition` 时可用 `when={setting="faceTheme",value="theme"}`。
  当前的字符串设置值与 `value` 完全相等时使用异形外框，其余值使用默认面板。
  设置预览与实际显示都读取当前有效值。设置键与预期值分别为最多 128 与 1024 字节的非空字符串。
  旧宿主可使用 `system.capabilities("widget.outline")` 检查支持。将异形作为必需行为的包在 manifest 的
  `requiredFeatures` 声明 `widget.outline`，待支持宿主发布后再上架。

  `dialog` 由 `widget.openDialog` 打开并收到 `context.surface="dialog"`；它复用同一套
  声明式/即时渲染、滚动、输入和 action 管线，但由宿主居中显示、绘制遮罩并隔离桌面输入。
  `popover` 由可信桌面手势调用 `widget.openPopover`，并锚定上一棵成功桌面 scene 中的
  稳定 `anchorKey`；回调收到 `context.surface="popover"`。
  直接桌面手势重复请求当前辅助面板时，宿主不重新打开。若此次点击按 `dismissOnOutside` 关闭弹窗，
  只发送关闭事件；否则保留现有场景、焦点和滚动状态。同一弹窗按组件实例、surface 和 title 识别。
  直接从有稳定 key 的桌面元素
  打开的 panel 或 dialog 还按该元素区分，popover 则按 anchorKey 区分。
  仅尺寸或位置变化不构成新弹窗。普通非手势调用
  保留既有刷新行为，更新内容仍使用 model 与 widget.invalidate()。点击非模态弹窗所属组件的桌面卡片时，
  宿主先处理该点击的操作。若操作打开另一个弹窗，宿主等旧弹窗关闭动画结束，再自动播放新弹窗的打开动画。
  没有打开新弹窗的外点及 Escape 分别按 `dismissOnOutside` 和 `dismissOnEscape` 关闭。
  关闭中的相同桌面请求不会反向重播打开动画。此行为保持 API/schema v2，不新增 feature。
  非模态辅助面板外仍分发桌面组件悬停。通过辅助面板内的可信指针操作调用 `widget.openPanel`
  打开另一面板时，宿主保留该次触发位置；切换面板会重新计算锚点，不沿用旧面板位置。
  `showTitle=true` 会启用宿主移动底栏并显示组件标题；默认值 `false` 表示无底栏，悬停时
  由宿主在左下角显示紧凑移动手柄、右下角显示缩放手柄，其余桌面 surface 均由组件内容和
  指针交互使用。
  `bottomBarHover` 只控制已启用底栏是否仅悬停显示。

#### 单实例与多个位置

清单省略 `instanceMode` 或使用 `"multiple"` 时，每次添加都会创建独立实例。
使用 `"single"` 时，在 `requiredFeatures` 中声明 `widget.singleInstance`。
同一配置内，同包的桌面、Dock 和状态栏位置共用一份 Lua 环境和 `setup` 模型。
在 `setup` 里建立数据订阅和计时器。把交互状态按 `context.placementId` 区分，
渲染时读取当前位置的配置。宿主使用独立的布局、焦点和命中区域。
单实例启动和全局设置事件使用实例自己的上下文。最后一处移除时释放运行资源，
全局偏好保留。预览环境独立，安装来源不改变权限要求。

```json
{
  "instanceMode": "single",
  "instanceSettings": ["refreshInterval"],
  "desktopSettings": ["showHistory"],
  "dockSettings": ["density"],
  "statusBarSettings": ["units"],
  "settingsPageIcon": "performance",
  "barChoices": ["cpu", "gpu", "memory"],
  "requiredFeatures": ["widget.singleInstance", "widget.barChoices", "widget.bar"]
}
```

单实例组件分别声明实例、桌面、Dock 和状态栏设置的字段键，未声明的范围不显示字段。
声明非空的 `instanceSettings` 会创建共享设置页，必须同时提供 `settingsPageIcon`。
共享页默认列在“扩展设置”中。清单设置 `"settingsPageInNavigation": false` 时，页面仍可从组件右键菜单和应用控制接口打开，
左侧导航不再为它列出入口。此字段只适用于有共享设置页的包，必须是布尔值。
可在 `widget.define` 的 `settings.instanceHeading` 中传入本地化的内容区标题，例如 `l10n.tr("settings.barModes")`。
该标题仅用于共享页，位置设置沿用原来的标题。
图标名支持 settings、widgets、display、performance、network、calendar、appearance。
实例字段与位置字段不得重叠。实例标量的 `storage.get` 和 `storage.set` 始终访问实例存储。
位置字段保存在各位置独立的存储中，使用各自的默认值。凭据、文件句柄、实体引用和宿主外观不用于跨位置共享。

普通和单实例包都可声明 `widget.barChoices` 和有序 `barChoices`。
两份键列表各最多 64 项，每个标识用 1–96 个英文字母、数字、下划线或连字符，不能重复或以双下划线开头。
使用 `barChoice.<标识>` 作为每种语言的菜单标签。前景、测量和弹窗回调读取 `context.barChoice`。
同包在同类栏、显示器范围重叠时，每项只能放一次。拖入时优先保留现有项，否则顺序选择空闲项。
无空闲项时无法拖入。右键可以换到其他空闲项。位置选择保存在布局里。

栏上显示内容、测量及点击动作由组件定义。可在栏上注册普通 click 区域并调用 widget.openPanel 打开详情。
再次点击同一个入口时，宿主按原有动画进度反向收放。组件通过订阅读取数据，不要求额外的面板订阅。

右键显示方式写入组件存储。需要在组件设置页同步管理时，为每项声明 `<标识>ReadoutMode`，
例如 `cpuReadoutMode`，分屏字段使用 `storage.monitorKey` 生成。选项值均为字符串。
`0` 自适应，`1` 单行，`2` 交替。CPU、GPU、内存、功耗还支持 `3` 仅第一项、`4` 仅第二项。
末屏和其余屏默认 `follow`，跟随本栏首屏。单实例包需要分栏配置时，在 `requiredFeatures` 中加入
`widget.dockReadoutModes`，并在 `instanceSettings` 中按读数声明独立的 Dock 字段，例如 `dock_cpuReadoutMode`。此时 `cpuReadoutMode` 只控制状态栏，
Dock 的末屏和其余屏使用 `storage.monitorKey("dock_cpuReadoutMode", role)`。
同一读数的两栏各自保存，右键、预览和设置页使用相同的字段。省略 Dock 首屏字段时，两栏沿用原来的共用设置。

#### 状态栏和 Dock

在清单的 `optionalFeatures` 添加 `widget.bar`，并用 `widget.hasFeature("widget.bar")` 判断
是否传入 `statusBar`、`dock`。旧宿主继续使用描述符的桌面 `render` 或 `view`。

- `statusBar={mode?, glyph?, icon?, size?, render?, panel?, panelWidth?, panelHeight?, panelOptions?}`。用 `glyph` 声明内置
  Fluent 单字形作为栏上内容，条目可与左侧原生按钮混排，也可放入右侧图标序列。声明 `render(context, model)`
  后，条目可与监控项混合排序，`glyph` 可作为自定义绘制失败时的回退。`render` 绘制前景内容，宿主
  绘制背景材质，并在分配的矩形内裁切前景。
  前景 `context.surface` 为 `"statusBar"`，可用 `layout.width()` 和 `layout.height()` 获取实际尺寸。
  支持 `widget.statusBar.merged` 时，`context.merged` 表示当前显示器的状态栏是否与 Dock 融合。
  在 `size` 与 `render` 中用同一条件选择布局。融合时仍使用状态栏的输入、菜单、弹窗及动画缓存，
  Dock 区域的组件仍走 `dock` 回调。旧宿主没有此字段，兼容包可按独立状态栏处理。
  自定义前景可用 `size(context, model)` 返回逻辑像素宽度，测量上下文的两个维度均为状态栏厚度，默认宽度为 28。
  纯图标采用与原生状态栏按钮相同的尺寸。`icon(context, model)` 可在这个按钮槽内绘制前景，仍须声明 `glyph`。
  支持此回调的宿主使用自定义图形，旧宿主和绘制失败时使用 `glyph`。需要自定义宽度时使用 `render` 与 `size`。
  两种条目都支持 `mode="placement"`（默认）和 `mode="shortcut"`。前者将桌面实例移到状态栏，后者保留
  桌面卡片并添加状态栏入口。声明 `widget.statusBar.modeChoice` 后也可用 `mode="both"`。
  从桌面拖入时由用户选择移动或映射，取消保留原布局。直接从添加组件入口放入状态栏时默认映射。
  选定的模式随布局保存，栏内排序不会改变模式。两种方式都沿用原实例及其存储。
  兼容早期宿主时将该能力列入 `optionalFeatures`，用 `widget.hasFeature("widget.statusBar.modeChoice")`
  探测后再传入 `"both"`，否则选择一种固定模式。只支持新宿主的包将该能力列入 `requiredFeatures`。
  声明 `panel` 时，点击图标或未绑定动作的自定义前景会以该条目为锚点打开独立面板，
  并执行专用的 `panel(context, model)`。回调中的 `context.surface` 为 `"popover"`。可以即时绘制，
  或探测 `view.surface.popover` 后返回视图树。
  纯展示条目可以在 `optionalFeatures` 声明并通过 `widget.hasFeature("widget.statusBar.optionalPanel")`
  探测省略面板的能力。省略 `panel` 时仍可声明自定义点击动作和右键菜单。
  `panelWidth` 默认 360，`panelHeight` 默认 200。两者均接受 1–720 的整数。
  缺少 `widget.bar.compactPanel` 时，宽度至少 200、高度至少 120。旧宿主会拒绝更小的直接声明。
  声明并探测 `widget.panel.options` 后，`panelOptions` 可传入下文的共用面板选项。里面的 `width`
  和 `height` 优先于 `panelWidth` 和 `panelHeight`，范围相同。默认标题是组件名称。
  状态栏面板的宽高使用逻辑像素，由宿主按入口所在屏幕的 DPI 换算。
  自绘关闭按钮调用 `widget.closePopover()`。
  右键点击单字形时，宿主向 `menu(context, model, request)` 投递组件菜单请求 `component.menu`。
  自定义前景通过 `interaction.region` 声明自己的组件菜单请求。
  区域可用 `tooltip` 声明悬停详情。宿主仅在命中该区域时显示详情。
- `dock={mode?, size?, render}`。默认 `mode="placement"` 将组件移到 Dock。
  声明 `widget.dock.modeChoice` 后可设 `mode="both"`。从桌面把单个组件拖到 Dock 的栏位或堆叠时，
  用户可以选择移动或映射。映射保留桌面卡片，共用同一实例和存储，拖回桌面时只移除映射。
  取消保留原布局，栏内排序和重启保留已选模式。直接添加到 Dock 时只在 Dock 显示。
  同一实例可在 Dock 和状态栏各显示一次。向另一栏拖放本体时，目标栏支持双模式即可选择移动或映射。
  选择期间目标栏预览映射，原位保留，确认后才保存布局。拖动已有映射跨栏时直接转移该映射，
  目标栏已显示同一实例或不支持映射时保持原位。两栏共享脚本和存储，分别测量、排序和处理输入。
  拖动 Dock 堆叠到状态栏时，若当前成员支持落位，可直接放置该成员，无需按 Ctrl。
  整个堆叠的移动及合并不弹出模式选择。将 Dock 堆叠放回桌面时，映射项只解除映射，
  其余成员按原有堆叠规则放回。单独移出当前项时只处理该成员。
  兼容旧宿主时可将该能力列入 `optionalFeatures`，探测后再传入 `"both"`，否则省略 `mode`。
  可选的 `size(context, model)` 返回主轴长度，单位为逻辑像素。
  测量时 `context.logicalSize` 的两个维度均为栏厚，`context.orientation` 给出
  `"horizontal"` 或 `"vertical"`。省略尺寸时宿主按栏厚分配主轴长度。
  `render(context, model)` 使用实际分配的 `layout.width()`、`layout.height()` 即时绘制。
  Dock 绘制和交互的 `context.surface` 为 `"dock"`。使用 `interaction.region` 提交点击和组件菜单区域。
  声明并探测 `view.surface.dock` 后，`dock.render(context, model)` 可以返回声明式布局树。
  例如返回 `view.button({key="play", label="▶", action={id="play"}})`，或继续用即时绘制。
  可聚焦的点击区域支持方向键移入、Tab / Shift+Tab 在组件内切换、Enter / 空格激活及 Escape 退出。
  键盘激活沿用点击动作，事件的 `source` 为 `"keyboard"`。
  声明并探测 `widget.invalidate.dockRect` 后，可用 `widget.invalidate({surface="dock",x=0,y=0,width=w,height=h})`
  刷新指定内容。坐标以组件左上角为原点，单位和绘图 API 一致。内容尺寸变化仍调用无参 `widget.invalidate()`。
  可见的桌面和栏组件随宿主维护周期检查入口脚本修改，热重载后保留原实例与栏位。
  每个显示器分别裁剪到组件可见区域，融合状态栏可合并刷新。旧宿主使用既有即时绘制和无参刷新。
  宿主将点击投递为现有的 `action` 事件，并使用现有的 `menu` 回调构建右键菜单。

两个栏位的 `interaction.region` 都可绑定 `events.doubleClick`。鼠标双击时第一次释放按单击处理。
第二次释放优先使用命中区域的双击绑定，投递 `action="doubleClick"` 和 `clickCount=2`。
命中区域未绑定双击时，第二次释放仍按单击处理。尚未支持栏位双击的较早宿主对两次释放都按单击处理。

`statusBar` 和 `dock` 可以直接引用同一对 `size`、`render` 函数。两个回调的参数都是 `context, model`，
测量时 `context.logicalSize` 和 `context.pixelSize` 分别提供逻辑像素和物理像素的栏厚，两轴均相等。
`size` 返回主轴逻辑长度，`render` 使用实际分配的物理像素矩形。状态栏的 `context.orientation` 固定为
`"horizontal"`。只有栏特有的行为才需要判断 `context.surface`，例如薄状态栏采用紧凑绘制。融合栏中的
Dock 条目仍使用 `"dock"`。状态栏独立弹窗使用专用的 `statusBar.panel`。
宽度依赖组件数据时，在数据变化后调用 `widget.invalidate()`。宿主按显示器、栏厚、DPI 和方向复用当前测量结果。

多块屏幕上的同一组件共享 `model` 和存储。排列顺序、显示范围和拖拽预览由宿主管理。

作者工具的 `preview --surface` 使用包的真实呈现方式。状态栏图标和自定义前景都用 `status-bar`，
点击后打开的独立面板用 `status-panel`，横向和纵向 Dock 用 `dock-horizontal` 和 `dock-vertical`。
`--bar-thickness` 适用于状态栏前景和 Dock，以逻辑像素指定栏厚。省略时，状态栏为 28，Dock 为 40。
选择 `--content-only` 可查看真实前景的透明像素。有关尺寸和布局的示例见
[栏组件开发](layout-system.md#status-bar-and-dock-widgets)。

### 实例上下文与操作

- `widget.apiInfo()`：返回当前 API 版本、支持版本和 feature ID。
- `widget.hasFeature(id)`：探测 feature。
- `widget.context()`：返回逻辑/像素尺寸、DPI、网格跨度、显示器范围、主题、
  辅助功能、语言区域、时区、可见/预览/选择状态和 surface。
- `widget.info()`、`widget.theme()`：兼容的实例与外观快照。`widget.theme().contentTheme`
  是宿主已经解析的前景配色：`0` 表示浅色/白色前景，`1` 表示深色/黑色前景；它与
  `bg`、alpha、壁纸和 normal/glass/acrylic 材质相互独立。`widget.context().theme.mode`
  的等价映射为 `"dark"` 使用浅色前景、`"light"` 使用深色前景。组件不得根据背景
  RGB 亮度或材质名称反推前景主题。
  在 `panel`、`dialog`、`popover` 回调内，主题快照、`ui.theme()` 和声明式颜色令牌
  使用宿主设置的“弹窗主题”；桌面回调继续使用组件卡片主题。弹窗打开时及设置变化时
  宿主会更新该主题。不要缓存桌面主题并用于弹窗。此行为纠正保持 API/schema v2，
  早期宿主仍可能让弹窗继承卡片前景主题。
- `widget.hasPermission(name)`：查询当前实例已授予权限。
- `widget.setTitle(text)`、`widget.invalidate()`、`widget.log(level, text)`。
- `widget.invalidate()` 请求刷新当前 surface。同一宿主事件/计时器回调内的重复请求
  可合并，宿主在回调结束、Lua 上下文恢复后绘制最终状态；不要依赖回调中途立即绘制。
  事件成功执行后的自动刷新仍保留，主动请求与自动刷新可以同时使用。
- v2 不暴露旧 `widget.setTimer/cancelTimer`；周期、延迟和绝对时间调度统一使用
  `schedule.every/after/at/timeline`。
- `widget.openSettings()`、`widget.openPanel(options)`、`widget.closePanel()`、
  `widget.openDialog(options)`、`widget.closeDialog()`。dialog 默认允许 Escape 关闭、
  不允许点击遮罩关闭；可用 `dismissOnEscape` 与 `dismissOnOutside` 显式调整。它不使用
  阻塞式系统模态循环。
- `widget.openPanel()` 不返回值（Lua 中为 `nil`），不提供“窗口已显示”的布尔确认。
  `pcall(widget.openPanel)` 的首个返回值只表示 Lua 调用未抛错。打开 panel 需声明
  `widget.panel`，返回声明式树还需 `view.surface.panel`；二者不要求额外敏感权限。
  panel 使用已加载实例的宿主回调，不要求 popover 的 `anchorKey`。
  真实宿主的打开/关闭事件为 `{kind="panel", action="opened"|"closed"}`。
  普通 desktop preview、lint 和 quality 不会验证桌面弹窗是否出现。
  `panel` 回调无需自行维护 `opened` 门控；若门控未置为 true 并返回 nil，将没有声明式内容。
- `title`、`width`、`height` 可覆盖各面板的默认值。普通面板默认 520×620，dialog 默认 520×420。
  非栏上普通面板和 dialog 的宽度限于 320–900、高度限于 280–900 像素。桌面 popover 默认 360×280，宽度限于 200–720、
  高度限于 120–720 像素。最终尺寸还受屏幕可用空间约束。
- Dock 或状态栏入口直接调用 `widget.openPanel()` 时，宽高和 `padding` 使用逻辑像素。
  栏上锚定的 `openPanel` 宽高各为 1–900。在同一栏上面板内通过用户操作原位切页时，沿用原锚点和这一尺寸范围。缺少 `widget.bar.compactPanel` 的旧宿主会把宽度补到至少 320、高度补到至少 280。
  紧凑弹窗应为内容、顶栏和边距预留空间，按实际可用区域布局。
  状态栏声明的面板使用相同单位。宿主先校验数值范围，再按入口所在屏幕的 DPI 换算并限制在可用空间内。
  标题栏与渲染时的 `ui.metrics().layoutRowHeight` 使用同一 DPI。组件绘图、输入和布局坐标使用物理像素，
  可从行高派生字号、间距和图标尺寸。此前在栏上入口手动换算 DPI 的组件应直接传未换算的尺寸。
- 在 `optionalFeatures` 声明并用 `widget.hasFeature("widget.panel.options")` 探测共用面板选项。
  `openPanel`、`openDialog`、`openPopover` 与 `statusBar.panelOptions` 都支持 `showHeader`、
  `padding`、`dismissOnOutside` 和 `dismissOnEscape`。省略某个值时沿用该入口的默认值。
  普通面板和 dialog 默认显示宿主顶栏，popover 默认随标题是否为空。非模态面板默认允许外点关闭，
  所有入口默认允许 Escape 关闭。旧宿主沿用这些默认值及原有参数。
- `showHeader=false` 隐藏宿主顶栏和可见关闭按钮，组件可在内容中提供自己的标题、操作和可聚焦的关闭按钮。
  用该入口对应的 `closePanel`、`closeDialog` 或 `closePopover` 关闭。
  此时默认四边距为 14 像素，与桌面紧凑 popover 一致。
  `padding=0` 可取消内容边距。整数 0–900 为统一边距，或传入
  `{horizontal=..., vertical=..., left=..., top=..., right=..., bottom=...}`。
  单边值优先于轴向值，省略的边使用宿主默认值。顶边距从宿主标题栏下沿起算。

最小 panel 定义（在 manifest 中声明上述两个 feature、`view.tree.core`、`l10n.basic`，
并翻译 `panel.open/title/content`；仅从按钮/菜单的用户 action 打开）：

```lua
local function panel(_context, _model)
    return view.column({key="panel.root", width="fill", children={
        view.text({key="panel.message", text=l10n.tr("panel.content")}),
    }})
end
return widget.define({
    view=function()
        return view.button({key="open", label=l10n.tr("panel.open"),
            action={id="openPanel"}})
    end,
    event=function(_context, _model, event)
        if event.kind == "action" and event.id == "openPanel" then
            widget.openPanel({title=l10n.tr("panel.title"), width=520, height=360})
        elseif event.kind == "panel" then
            widget.log("info", "panel lifecycle: " .. tostring(event.action))
        end
    end,
    panel=panel,
})
```
- `widget.openPopover(options)`、`widget.closePopover()`：`anchorKey` 必填且必须属于当前
  desktop surface 中已启用、可见命中的元素。调用只在直接可信桌面手势中成功并返回 true；
  支持 `auto/top/bottom/left/right/topStart/topEnd/bottomStart/bottomEnd`，auto 会按当前
  工作区空间选择并最终钳制。标题省略时使用无标题栏紧凑 chrome；默认点击外部或 Escape 关闭。

#### 弹窗和悬浮层圆角

Lua 自绘窗口的 `cornerRadius` 使用**物理像素**，默认 18，接受 0 至 2048 的整数。
0 表示直角。半径最多为当前外框短边的一半，缩放窗口时会按作者传入的原值重新计算。
此字段不随显示器 DPI 放大，包括从 Dock 和状态栏打开的面板。外框绘制、毛玻璃和交互边缘使用相同的半径。
窗口很圆时，注意给靠近角落的按钮留出空间。可在绘制时用 `widget.theme().cornerRadius` 读取半径。

| 调用或声明 | 在 manifest 中声明并探测的可选能力 |
| --- | --- |
| `widget.openPanel`、`widget.openDialog`、`widget.openPopover`、`statusBar.panelOptions` | `widget.panel.cornerRadius` |
| `widget.openFloating`、`widget.updateFloating` | `widget.floating.cornerRadius`，另需 `widget.floating` |

```lua
-- 在已有的可信操作回调中调用。旧宿主省略新增字段。
local options = {width=420, height=320}
if widget.hasFeature("widget.panel.cornerRadius") then
    options.cornerRadius = 12
end
widget.openPanel(options)

-- 已打开的浮层可以单独修改，更新其他选项时保留原半径。
if widget.hasFeature("widget.floating.cornerRadius") then
    widget.updateFloating("tools", {cornerRadius=0})
end
```

`background="none"` 的浮层保留作者自己的形状和命中区域，生效半径为 0。
切回 `"popup"` 后恢复先前配置。非法半径在面板选项解析时报告 Lua 错误，在浮层接口返回
`nil, "invalidOptions"`。不支持上述 feature 的早期宿主可能拒绝带新字段的浮层配置。
这些选项只影响组件自绘窗口。原生集合、系统菜单和设置窗口仍由宿主管理。

用 `snowwidget capabilities` 检查 `preview.surfaces` 和 `preview.cornerRadius`。
普通面板、对话框、锚点弹窗的预览名称为 `panel`、`dialog`、`popover`。
这三种以及 `floating`、`status-panel`、`dock-panel` 都可传 `--corner-radius 12` 模拟带背景的窗口。
预览直接调用内容回调，不执行开窗操作。状态栏预览会读取 `statusBar.panelOptions.cornerRadius`，
其余按需显式传入。不要与 `--content-only` 同用。预览返回的 `cornerRadius` 包含最终画布的缩放比例。

### 独立悬浮层

在 manifest 的 `optionalFeatures` 声明 `widget.floating`，使用前调用
`widget.hasFeature("widget.floating")`。返回声明式视图时还要声明并探测
`view.surface.floating`，以及用到的视图能力。API 和 schema 仍为 2。
同一版本的早期宿主也可能没有这两个 feature，可保留原有桌面或 panel 入口作为降级。
发布依赖该能力的包前，先确认面向用户发布的宿主已支持。

每个实例可同时打开 8 个浮层，宿主共 32 个。ID 为 1 至 128 字节的 UTF-8 字符串，不能含 NUL。
不同实例可使用相同 ID。浮层不占用普通面板的打开名额，点击外面不会关闭它。
原弹窗仍遵守自己的外部点击规则。模态对话框期间暂停浮层输入。

切页、隐藏桌面、收起栏入口或鼠标移出仅悬停显示的组件时，已打开的浮层继续显示和接收交互。
只要还有未关闭的浮层，组件实例就保持运行，定时器不会因桌面入口隐藏而暂停。
游戏模式会暂时隐藏浮层并取消正在进行的拖动，退出时恢复仍打开的窗口。游戏模式的数据采样限制仍然生效。
最后一个浮层关闭后，宿主按其余入口的可见性和运行规则决定是否暂停实例。
用户可从桌面或栏入口的组件总菜单管理各窗口，包括置顶、锁定位置、穿透、复位和关闭。
只有一个窗口时，在“悬浮层”下直接列出操作。多个窗口时按窗口分组。
浮层内右键仅展示作者通过 `contextMenu` 和 `menu` 返回的项目。没有可见项就不弹菜单。
两种 scope 都不会附加组件设置、删除、悬浮层管理、组件面板快捷入口或桌面可见性选项。
回调可用 `request.surface == "floating"` 和 `context.floatingId` 区分各窗。
即使窗口完全穿透或不带标题栏，也要给用户保留易发现的组件入口。

| 调用 | 行为 |
| --- | --- |
| `widget.openFloating(id, options?)` | 仅新建时需要用户可信操作。重复打开同一 ID 保留现有窗口和选项。 |
| `widget.updateFloating(id, changes)` | 仅修改传入的配置。拖动中仅允许单独更新下述 `followPoint`，修改普通配置会返回 `nil, "dragging"`。 |
| `widget.closeFloating(id)` | 异步关闭指定窗口。组件卸载或重载时宿主回收全部所属窗口。 |
| `widget.floatingInfo(id)` | 返回 `opened/visible/focused/dragging/position/width/height/cornerRadius`。等到 opened 再读实际尺寸。 |
| `widget.listFloating()` | 当前实例的 ID 数组，排除关闭中的窗口。 |
| `widget.invalidate({surface="floating", floatingId=id})` | 从定时器或其他表面单独刷新该窗口。 |

写操作返回 true 表示宿主已接收请求。失败返回 nil 和错误码，例如 `gestureRequired`、
`featureNotDeclared`、`invalidId`、`invalidOptions`、`quotaExceeded`、`closing`、
`notFound`、`rendering` 或 `hostUnavailable`。不要在绘制回调中开关或修改窗口。
预览、试加载不创建真实窗口。

| 选项 | 默认值与规则 |
| --- | --- |
| `width/height`、`minWidth/minHeight` | 外框默认 320 × 240，最小默认 32 × 32，取值 32 至 2048 DIP。每边最多 4096 像素。放置和调整大小时，外框尺寸以目标显示器的完整屏幕为限。 |
| `background`、`showHeader`、`title`、`padding` | 默认 `"popup"` 使用弹窗材质，`"none"` 透明。标题栏默认显示，高 40 DIP，默认标题为组件名。内边距默认 12 DIP，允许 0 至 512，须留出内容空间。 |
| `position` 或 `placement` | 二选一。`position` 与 `floatingInfo` 的位置都相对所在显示器工作区左上角，以 DIP 表示，允许负值。`placement` 支持 `anchor` 取 `center`（默认）、`cursor`、`topLeft/topRight/bottomLeft/bottomRight`。中心和四角按完整屏幕计算，角落默认 `inset=16`，另可传 `offsetX/offsetY`。初次优先鼠标所在屏，偏移均为 DIP。 |
| `draggable/resizable` | 默认可拖动、不可缩放。标题栏可拖，内容区由作者指定拖动区域。启用缩放后可拖右下角。 |
| `hitTest` | 默认 `"bounds"` 接收窗口范围内的输入。`"regions"` 仅宿主标题栏、缩放手柄、控件和注册的命中区域接收输入，其余穿透。`"none"` 全窗穿透。透明像素不会自动生成命中区。 |
| `focus/closeOnEscape` | 默认 `"onClick"` 点击激活，`"none"` 适合宠物。Esc 默认不关闭，设为 true 后可在窗口获得焦点时关闭。 |
| `scope/opacity` | 可省略 `scope`。`"page"` 和 `"instance"` 均跨页保留，直到关闭或实例卸载。整体不透明度为 0.05 至 1，默认 1。 |
| `rememberPosition/rememberSize` | 均默认 false。启用后用户拖动或缩放结束时保存，按实例和 ID 在下次打开时恢复。不会在启动时自行开窗。 |
| `defaultTopmost` | 仅创建时可用，默认 false。声明并探测 `widget.floating.defaultTopmost`。用户可取消置顶，同一窗口再次打开或更新不覆盖用户选择。全屏、模态及隐藏策略仍生效。 |
| `startDrag` | 仅创建时可用，默认 false。声明并探测 `widget.floating.dragDrop`。在桌面区域的 `dragStart` 动作中接续当前拖动，初始居中于指针，须允许拖动且不能整窗穿透。 |
| `followerId` | 仅创建且配合 `startDrag=true` 使用。声明并探测 `widget.floating.followDrag`。指向同实例内另一个已创建的浮层。此能力还提供 `placement.anchor="widget"`，以桌面组件中心为起点，优先于记忆位置。 |
| `placementBounds` | 需要 `widget.floating.placementBounds`。仅用于 `background="none"` 且 `showHeader=false` 的窗口。创建或更新时可传落位包络框，默认使用整个外框。 |

使用 `widget.define` 的 `floating(context, model)` 绘制内容。和事件一样，`context.surface`
为 `"floating"`，`context.floatingId` 指定窗口。各窗共享实例模型，各自维护内容尺寸、命中、滚动和焦点。
普通动作的 `event.surface` 和 `event.floatingId` 指明来源。生命周期使用 `event.kind == "floating"`，
`event.action` 为 `opened/failed/closed/visibilityChanged/focusChanged/dragStart/dragMove/dragEnd/dragCancel/boundsChanged/followMove`。
拖动与缩放分别用 `reason="move"` 和 `"resize"`。窗口事件本身不授予可信操作。
在浮层事件中调用 `animation.requestFrame` 时为每个窗口使用独立帧名，隐藏或关闭会取消该窗口待处理的帧。

桌面即时模式可在 `interaction.region` 绑定 `events.dragStart={id="take"}`。
左键移过系统阈值后派发一次 `kind="action", action="dragStart"`，消耗这次点击。
不要同时绑定指针捕获、控件或图片拖动。该回调可先创建一个锚在 `widget` 的跟随窗，再创建
一个 `startDrag=true` 的新窗口。已有 ID 不会重新发起拖动。手势不可延迟或用于其他受限操作。
松手时，在拖动窗的 `dragEnd` 读取 `dropTargetKey`。命中同实例其他浮层的区域时另有
`dropFloatingId`，命中桌面区域时只有键。未命中、取消或缩放时都没有这两个字段。
宿主跳过正在拖动的浮层和鼠标穿透区域，只检查松手点最上层的可见窗口。
其他应用、任务栏或浮层挡住目标时，拖放不会穿过它们命中下方的区域。
取消从桌面接续的拖动会关闭新拖动窗，临时道具应在正常松手时自行关闭。

拖动窗与跟随窗在移动中可跨屏或部分移出屏幕。松手先按指针位置判定放置目标，
再检查仍打开的窗口。包络框完整落在单屏内的窗口保持原位。跨屏时选择包络框覆盖面积最大的屏幕，
面积相同时优先指针所在屏。完全离屏时选择最近的屏幕。宿主按目标屏幕的 DPI 换算尺寸，
仅沿越界方向移回完整屏幕内，允许与任务栏、工具栏或 Dock 重叠。需要最终位置时，
在 `boundsChanged` 后读取 `widget.floatingInfo(id)`。

`placementBounds` 用相对于外框的比例表示，例如 `{left=0.2,top=0.1,right=0.8,bottom=0.9,marginPx=5}`。
四边默认值分别为 0、0、1、1，须满足 `0 <= left < right <= 1` 和 `0 <= top < bottom <= 1`。
`marginPx` 是 0 至 4096 的物理像素整数，默认 0。仅越界的轴向内留出此距离，空间不足时优先完整显示包络框。
宿主按包络框选屏和校正位置，透明留白可以伸出屏幕。此选项不裁剪绘制、不改变命中区域，
也不在拖动、跟随或逐帧播放时重新定位窗口。更新时整个表一并替换。

跟随窗在拖动期间接收 `followMove`，`offsetX/offsetY` 是目标相对其中心的 DIP 偏移，默认目标为指针。
跟随仅限可见、可拖动、位置未锁定的原窗口。松手、取消或关闭即停止，同 ID 重建不会接手。
旧宿主上按能力分别省略这些选项与事件绑定，保留单击操作。

需要跟踪拖动轨迹时，额外声明并探测 `widget.floating.dragMotion`。创建拖动窗时传
`startDrag=true, followSpeed=290` 即可启用。速度范围 64–1200 DIP/秒，跟随窗会逐步加速，
接近目标时减速，在距离目标约 45 DIP 处停止。省略时保持原有速度和 56 DIP 间距。

- 拖动窗的 `dragStart` 和合并投递的 `dragMove` 会给出 `dragX/dragY`，单位为相对外框左上角的 DIP。
  按此处坐标绘制抓手，贴近边缘时允许道具伸出屏幕。只有指针移动时才投递 `dragMove`。
- `dragMove` 的 `travelX/travelY` 是指针位移，`followMove` 的同名字段是跟随窗实际移动的 DIP 数。
  跨屏切换时跟随窗位移重置为零。按位移推进步幅，静止时可按需用窗口独立的动画帧。
- 传有 `followerId` 时，可在本次拖动过程中调用
  `widget.updateFloating(id, {followPoint={x=48,y=80}})` 指定跟随目标，坐标为当前拖动窗外框内的 DIP。
  不可混传其他更新项。松手即清除。此调用不移动拖动窗，也不触发重新布局。

即时模式在 `interaction.region` 注册 `dragWindow=true`，声明式模式可在支持该属性的节点上设置。
按下后超过系统拖动阈值才移动窗口，拖动结束不会再执行点击。输入框、受控控件、捕获指针和图片拖动优先。
有重叠时使用最上层命中目标，子按钮可单独响应点击。绘制和命中都使用内容区本地坐标。
下面的示例从同一动作打开工具窗和无背景宠物，使用 `interaction.region`、`view.tree.core`、
`view.surface.floating` 和 `l10n.basic`，需要提供示例中的翻译键。

```lua
return widget.define({
    view = function()
        return view.button({key="show", label=l10n.tr("show"), action={id="show"}})
    end,
    event = function(ctx, model, e)
        if e.kind ~= "action" or e.id ~= "show" then return end
        if not widget.hasFeature("widget.floating") then return end
        if widget.hasFeature("view.surface.floating") then
            widget.openFloating("tools", {title=l10n.tr("tools"), resizable=true,
                rememberSize=true, rememberPosition=true})
        end
        widget.openFloating("pet", {width=128, height=128, background="none",
            showHeader=false, padding=0, focus="none", hitTest="regions",
            placement={anchor="bottomRight", inset=32}})
    end,
    floating = function(ctx)
        if ctx.floatingId == "tools" then
            return view.text({key="handle", text=l10n.tr("move"), dragWindow=true})
        end
        local x, y = layout.width()/2, layout.height()/2
        local r = math.min(x,y)*0.8
        draw.circle(x,y,r,0x58BDD0)
        interaction.region({key="body", dragWindow=true, cursor="hand",
            shape={type="circle", x=x, y=y, radius=r}})
    end,
})
```

用 `snowwidget capabilities` 检查 `preview.surfaces` 和 `preview.floatingId`。
`snowwidget preview <包目录> <输出.png> --surface floating --floating-id pet --panel-width 128 --panel-height 128 --content-only`
直接调用指定 ID 的内容回调，宽高为内容像素。移除 `--content-only` 可查看带背景的预览。
预览不执行开窗动作、宿主标题栏或鼠标路由，拖动、穿透、焦点及多屏移动需要在桌面检查。

### `view.tree.core` 声明式视图

当前过渡 feature `view.tree.core` 提供 `view.box/row/column/stack/text/image/button/icon/
iconButton/shape/progressBar/progressRing/spacer`；额外的 `view.dataSeries` feature 提供
`sparkline/lineChart/barChart/waveform/spectrum`，`view.statusVisuals` 提供
`badge/divider/meter`，`view.selectionControls` 提供 `toggle/checkbox`，
`view.actionControls` 提供 `link/radioGroup/slider`，
`view.inputControls` 一次提供 `textInput/textArea/searchBox/numberInput/select`，
`view.keyboardNavigation.basic` 提供桌面与活动 panel surface 的通用宿主键盘焦点与激活，
`view.keyboard.events` 提供聚焦元素不可取消的按下/释放观察事件，
`view.keyboard.accessKey` 提供宿主管理的组件内 Alt 访问键和快捷键语义文本，
`view.pointer.events` 提供显式的声明式 pointerMove/wheel 观察，
`view.focus.request` 将可信手势焦点请求扩展到任意可聚焦声明式元素，
`view.flex.layout` 提供 row/column 主轴切换、换行与多行交叉轴对齐，
`view.flex.sizing` 提供线性布局的 basis/grow/shrink 尺寸分配，
`view.text.flow` 提供文本块的换行、行数、溢出和垂直对齐，
`view.text.typography` 提供字体粗细、字形、行高和字距，
`view.text.locale` 提供 BCP 47 locale 与双向文本基准方向，
`view.theme.tokens` 提供宿主解析的声明式语义颜色，
`view.tooltip` 提供宿主管理的字符串元素提示，`view.tooltip.rich` 提供有界标题+正文描述，
`view.layout.overflow` 提供容器后代裁剪，`view.shadow` 提供有界宿主阴影，
`view.image.tint` 提供保留图片 alpha 的 RGB 着色，
`view.transform.basic` 提供布局后的平移、统一缩放和变换原点，
`view.transform.affine` 提供非统一缩放、旋转、斜切和精确逆矩阵命中，
`view.transition.visual` 提供宿主驱动的有限视觉样式过渡，
`view.transition.transform` 将该过渡扩展到声明式 transform，
`view.state.selected` 提供通用受控选中样式，`view.checkbox.indeterminate` 提供复选框混合态，
`view.progress.indeterminate` 提供宿主驱动的不确定进度条与进度环，
`view.state.visibility` 明确区分参与布局的隐藏状态与完全折叠状态，
`view.input.selection` 提供文本输入的受控选区，`view.input.required` 提供表单必填语义，
`view.keyboardNavigation.order` 提供显式焦点参与和顺序，
`view.grid.uniform` 提供基础 `grid`，`view.grid.placement` 提供显式格位与跨度，
`view.grid.tracks` 提供受限 fixed/auto/fr/minmax 列轨和行轨，
`view.flow.wrap` 提供横向换行 `flow`，`view.identity.diagnostics` 提供开发者场景标识。
`view.scroll` 提供宿主滚动视口，`view.scroll.initialTarget` 提供首次声明式定位，
`view.collection.basic` 提供基础集合，
`view.collection.orientation` 提供普通 list 横纵方向，
`view.collection.virtual.orientation` 提供 fixed/variable virtualList 横向主轴，
`view.collection.selection` 提供受控单选/多选，`view.collection.stickyHeaders` 提供 eager 纵向分组标题，
`view.collection.contentStates` 提供空态/加载态，
`view.collection.virtual` 提供固定行高虚拟集合与可见范围查询，
`view.collection.virtual.stickyHeaders` 提供 virtualList 的全局分组索引与窗口外活动标题，
`view.collection.virtual.variableExtent` 为 virtualList 增加宿主测量的可变主轴尺寸；
`view.styledText.basic` 提供有界样式 span，`view.styledText.inlineIcons` 提供宿主图标字体 span，
`view.styledText.actions` 提供精确行内交互目标，
`view.monthCalendar` 提供受控月历日期网格，
`view.logicalSlots` 提供与 manifest 宿主管理槽位严格对应的 `slotSurface/slotItem`，
`view.logicalSlots.dropStyle` 提供主题感知、宿主有界的合法拖放目标样式，
`view.logicalSlots.emptyContent` 提供与宿主空快照绑定的单节点槽位空态，
`view.referenceIcon` 提供只接收实例自有 opaque ref 的宿主图标节点。

探测 `view.identity.diagnostics` 后，任意声明式节点可增加可选 `debugName` 和 `testId`。
`debugName` 是 1–256 UTF-8 字节且不含控制字符的开发者可读名称；`testId` 是 1–128 字节、只接受 ASCII
字母数字及 `._:-/` 的稳定测试选择器。两者只进入设置页“复制诊断”导出的 desktop 与辅助
surface 场景快照，快照同时包含节点类型、全局 key、树深度和最终布局 frame。它们不参与
diff、布局、绘制、命中、焦点、action target 或 UIA AutomationId；行为身份仍必须使用全局唯一
`key`。省略字段不产生额外输出，显式空字符串会拒绝本次树提交。

`view.layout.constraints` 为所有节点提供 `minWidth/maxWidth/minHeight/maxHeight` 数值约束、
`aspectRatio` 和统一 `margin`。尺寸约束与外边距是 0–4096 的有限逻辑单位，同一轴的最小值不得大于最大值；
宽高比表示 `width / height`，范围 0.01–100。约束会参与固有尺寸、fill/flex 分配以及
grid/flow/scroll 子项布局，而不是只在绘制时裁切；与宽高比不可能同时满足的最小/最大约束，
或不符合宽高比的双固定尺寸会拒绝整棵新树并保留上一棵有效树。
`margin` 由父布局保留在节点 frame 之外，参与线性分配、grid cell、flow 换行、stack inset、
scroll content extent 和虚拟 item extent；同级间的公共间隔仍优先使用父容器 `gap`。
`view.layout.edgeInsets` 将 `margin/padding` 扩展为数值或边距表。数值表示四边相同；
`{ horizontal = 12, vertical = 6 }` 分别设置左右和上下，`{ top, right, bottom, left }`
可按边设置。轴值会先展开，显式边值随后覆盖对应轴；每个已声明值仍须位于 0–4096。
不接受 CSS shorthand 字符串、数组或未知字段。方向值会实际参与固有尺寸、布局、滚动范围、
文本/图片内容区和宿主输入控件命中，而不是只影响背景绘制。
`view.positioning.basic` 为 stack 的直接子节点提供
`offset = { x?, y? }`（每轴 -4096–4096）和 `zIndex`（-1024–1024）。offset 只移动
视觉 frame，不占用或重新分配布局空间；zIndex 只决定稳定绘制顺序和重叠区域命中顺序，
相同值仍保持声明顺序。其他父容器不得使用非零 offset/zIndex，语义与键盘顺序仍保持原声明顺序。
容器可用 `clip = true` 将后代绘制、指针命中、宿主输入和语义可见范围裁剪到自身 content rect；
叶节点使用 clip 会拒绝整棵新树。当前不支持任意裁剪路径或通过 offset 脱离 stack 建立绝对布局。
新组件应在探测 `view.layout.overflow` 后使用 `overflow="visible"|"clip"`；`clip=true`
仅作为兼容写法保留，同时声明两者时必须表达相同结果。`shadow={color,blur,offsetX,offsetY,alpha}`
由宿主最多 16 层受控衰减绘制，blur 限制为 0 到 64，不参与布局或扩大命中区；对应 feature
为 `view.shadow`。图片在探测 `view.image.tint` 后可声明 `tint=0xRRGGBB`，宿主替换 RGB、
保留源 alpha，并继续遵循 fit、alignment、interpolation 和节点 opacity。

未指定背景的 `view.button` / `view.iconButton` 使用当前主题前景的半透明填充，
并提供悬停、按下反馈及内侧细边框；浅色表面使用深色填充，深色表面使用浅色填充。
显式背景和状态样式优先，`borderWidth=0` 可关闭默认边框。此默认外观调整保持 API/schema v2。

探测 `view.theme.tokens` 后，所有声明式 RGB 颜色槽都可用下列字符串代替
`0xRRGGBB`：

```lua
style = {
    background = "surface",
    foreground = "textPrimary",
    borderColor = "border",
}
hoverStyle = { background = "surfaceVariant" }
```

稳定 Token 为 `widgetBackground/surface/surfaceVariant`、
`textPrimary/textSecondary/textDisabled`、`border/borderStrong`、
`systemAccent/accentText` 和 `info/success/warning/error`。它们适用于
`style` 及全部状态样式的 `background/foreground/borderColor`、styledText span 的
`foreground/hoverForeground/pressedForeground`、`shadow.color` 和图片 `tint`。
宿主在状态样式合并之后、transition 之前按当前组件主题和系统强调色解析，因此 Token
之间的状态变化仍可由 `view.transition.visual` 插值。高对比度模式改用 Windows 系统窗口、
文本、选中和禁用色；Token 不会把系统颜色数值暴露为可持久化品牌色，也不适用于即时绘制 API。
该能力无需权限。未知字符串会拒绝整棵新树并保留上一棵成功树。

语义 Token 使用宿主已经解析的前景主题，不根据组件背景色、壁纸亮度或材质名称自行切换。
因此浅色 glass/acrylic 可以配浅色前景，深色材质也可以配深色前景。组件若允许用户分别选择
材质和前景配色，必须把两者作为独立状态；跟随个性化时应让 Token 或上述
`contentTheme`/`context.theme.mode` 决定前景。预览时应分别覆盖材质与前景主题，至少检查
`--appearance acrylic-light --storage followPersonalization=0 --storage __contentTheme=0/1`
以及对应的深色材质组合，不能只检查 dark/light 外观默认配对。
内置预设的默认值不是按名称后缀推导：`dark/glass-dark/glass-light/glass-transparent/acrylic-dark` 默认
`contentTheme=0`（浅色/白色前景），`light/acrylic-light` 默认 `contentTheme=1`
（深色/黑色前景）。其中 `glass-light` 默认仍是浅色文字；组件和工具不得把所有 `*-light`
直接解释为深色文字。
`textPrimary/textSecondary/textDisabled` 直接表达前景层级；`surface/surfaceVariant` 仍会混入
组件背景色，组件必须验证它们与独立前景组合后的对比度。若内部表面和所选前景不能保持可读，
应按 `contentTheme` 选择对比明确的内部表面调色板，而不是重新读取背景亮度来决定前景。

探测 `view.transform.basic` 后，任意节点可声明
`transform={translateX?,translateY?,scale?,originX?,originY?}`。平移每轴限制在
-4096–4096，统一正数 scale 限制为 0.05–8，归一化原点限制为 0–1；嵌套累计缩放必须保持
在 1/64–64。变换在布局后应用并由后代继承，绘制、命中、宿主输入、裁剪和 UIA 边界使用
同一结果。探测 `view.transform.affine` 后还可加入 `scaleX/scaleY` 正数乘数、
`rotate`（-360–360 度）以及 `skewX/skewY`（各 -80–80 度）。局部顺序固定为
scale → skew → rotate → translate；每个最终局部缩放轴仍须保持 0.05–8，嵌套仿射矩阵的最小/最大伸缩轴
仍限制为 1/64–64。旋转命中使用逆矩阵恢复原始 rect/roundedRect/circle 或文本片段，而 UIA
继续暴露变换后的轴对齐包围框；slider 值按旋转后的真实轨道投影。宿主管理的输入代理、
scroll viewport 和逻辑槽位只接受正向轴对齐变换，带裁剪的节点也不接受非轴对齐矩阵，
避免用不精确 AABB 冒充可操作或裁剪区域。透视变换不属于二维组件 scene API。

探测 `view.transition.visual` 后，任意节点可声明：

```lua
transition = {
    durationMs = 120,
    easing = "easeOut",
    properties = { "background", "opacity", "transform" },
}
```

`durationMs` 是作者声明的基础时长；用户选择的宿主动画速度会调整实际呈现时长，
不改写组件提交的树或描述符。更新、入场和退场采用同一倍率，见下文“宿主动画偏好”。

`properties` 必须包含 1–4 个不重复的白名单名称；`durationMs` 默认为 120、范围为
1–2000，`easing` 默认为 `easeOut`，也可使用 `linear/easeIn/easeInOut`。稳定 key 节点的
解析后样式目标变化时，宿主插值 background/foreground/borderColor/opacity；颜色只有旧值和
新值都显式存在时才插值，颜色出现或消失会直接切换，未声明 opacity 按 1 参与插值。
探测 `view.transition.transform` 后，`properties` 还可包含 `transform`：宿主逐项插值平移、
缩放、原点和斜切，并沿最短角度路径插值旋转；未声明 transform 按单位变换参与过渡。
transform 插值只改变呈现矩阵，命中、宿主控件和 UIA 几何会在新 scene 提交时原子切换到
目标矩阵，不会暴露逐帧中间几何。

探测 `view.transition.layout` 后，`properties` 还可包含 `layout`。已绘制节点保留稳定 key 和父节点时，
它的位置、尺寸和绘制裁剪从上一帧过渡到目标布局。在容器上声明后，子节点继承该过渡，子节点也可声明自己的时长
和缓动。文字和形状按插值后的节点矩形绘制，字号、圆角和边框宽度保持其声明值。途中再次改变布局会从最后绘制的
位置继续。宿主逐帧应用绘制几何，滚动偏移和虚拟窗口平移直接应用。命中区域、宿主输入控件和 UIA 在 scene
提交时使用目标布局及其裁剪。

探测 `view.transition.enter` 后，任意节点还可单独声明：

```lua
enterTransition = {
    durationMs = 160,
    easing = "easeOut",
    opacity = 0,
    transform = { scale = 0.92, translateY = 6 },
}
```

`opacity` 与 `transform` 至少提供一个；它们表示入场起点，终点仍是节点正常解析出的目标样式和
transform。transform 是完整起始变换，省略字段使用单位变换默认值，不从目标 transform 逐字段
继承。首次整棵 scene 提交不会让全部节点集体入场；只有宿主已经成功提交过该 surface 后首次
出现的新稳定 key 才执行。预览、计时器不可用或宿主有效动画偏好关闭时直接显示终点。入场只影响
呈现，节点的命中、宿主控件和 UIA 从 scene 提交起即使用目标几何。

探测 `view.transition.exit` 后，同一描述结构也可用于 `exitTransition`，其中 opacity/transform
表示退场终点。新 scene 不再包含稳定 key 时，宿主从上一呈现状态创建不可交互的旧子树快照，
快照随退出时最近的存活祖先的内容框、呈现变换和裁剪移动，同时继续插值到退场终点。祖先从呈现中消失后，
快照沿用最后一次绘制的位置和裁剪。新 scene 的命中、焦点、宿主控件和 UIA 会立即提交，快照不会
继续接收动作、右键菜单或可信手势。移除的父节点声明退场时由它承载仍被移除的后代，已经在新
scene 中复用的后代 key 会从快照剔除；没有退场的祖先不会阻止更深层节点使用自己的声明。
同一 surface 最多保留 512 个快照节点，快速连续更新超过额度时最早的退场直接结束；key 在后续
scene 重新出现会取消同 key 的旧快照。预览、无计时器或宿主有效动画偏好关闭时不保留快照。

阴影参数、圆角和边框宽度仍不能作为 transition 插值属性；出现/移除期间只开放 opacity 与
完整 transform 端点。

桌面与 panel/dialog/popover 各自维护过渡状态，插值帧只重绘上一棵成功提交的 scene tree，
不会每帧重新调用 Lua `view()`。未绑定节点 pointer action 的 hover/pressed 状态变化也走
同一条已提交 scene 快速重绘路径；绑定动作时先向 `event.kind="action"` 投递精确节点事件，
再由组件提交下一棵树。目标样式来自新 scene 或宿主 hover/pressed/focus 等状态；
预览、宿主计时器不可用或宿主有效动画偏好关闭时直接显示最终样式。隐藏、关闭 surface、
热重载和卸载会清理待执行过渡。该能力不要求权限，组件不能覆盖宿主用户选择的动画偏好。

**宿主动画偏好。** 动画与性能设置对宿主管理的声明式过渡、不确定进度动画和原生 marquee
提供“跟随系统 / 始终开启 / 关闭动画”。跟随系统读取 Windows 动画偏好；始终开启允许这些
宿主视觉效果忽略 Windows 动画开关；关闭动画直接显示目标样式，释放退场快照，并将 marquee
停在起点。此偏好不改写 `widget.context().accessibility.reducedMotion`：该字段继续表示系统
减少动态效果状态，也不修改 `animation.requestFrame` 的既有系统状态拒绝规则。因此始终开启
不保证所有 Lua 自制动画运行，关闭宿主动画也不会强行取消第三方已接受的逐帧请求。

“快 / 标准 / 慢”的实际过渡时长分别为基础 `durationMs` 的 0.7 / 1 / 1.4 倍，按毫秒取整。
不确定进度动画采用相同周期倍率，marquee 的实际滚动速度为基础 `speed` 除以该倍率。
更改宿主启停或速度会结算当前声明式过渡，后续目标变化使用新偏好；重复应用相同偏好不会
重新启动过渡。预览始终静态，不依赖用户当前动画偏好。

动画更新上限与节能策略可延后逐帧更新，但不缩放业务时钟、`frame.now/deltaMs` 或命名定时器
的截止时间，也不改写 `whenHidden`、数据源采样间隔和权限。刷新合并仍可能等待下一次宿主帧；
直接交给 Windows 合成器运行的动画不承诺服从同一逐帧更新上限。旧宿主没有这些偏好，仍按其
原有系统动画策略和基础时长运行；组件不能把偏好是否存在作为新 feature 可用的证据。

探测 `view.state.visibility` 后，节点可声明 `visibility="visible"|"hidden"|"collapsed"`。
`hidden` 仍参与父布局，但整棵子树不绘制、不可命中、不创建宿主输入，也不进入 UI Automation；
`collapsed` 则不占用布局空间。旧 `visible=false` 固定等价于 collapsed，`visible=true` 等价于 visible。
同时声明两种写法时必须一致，且 `hidden` 不得与旧布尔写法混用。`opacity=0` 只改变绘制透明度，
节点仍可交互，不能用作隐藏状态。
每次 `view(context, model)` 返回一棵完整树；所有节点必须提供全树唯一、1–128 字节的
稳定 `key`。宿主先完整解析、校验和布局，再原子替换上一棵成功树；回调或校验失败时
继续显示上一棵树，不留下半棵树或空白交互区。

```lua
local function buildView(context, model)
    return view.column({
        key = "root",
        width = "fill",
        height = "fill",
        padding = 12,
        gap = 8,
        alignItems = "stretch",
        justifyContent = "center",
        children = {
            view.text({
                key = "status",
                text = model.status,
                width = "fill",
                textAlign = "center",
                fontSize = 18,
                style = { foreground = 0xFFFFFF },
            }),
            view.button({
                key = "refresh",
                label = l10n.tr("lua_widget.example.refresh"),
                height = 36,
                action = { id = "refresh" },
                events = {
                    contextMenu = { id = "refresh.menu" },
                },
                style = { background = 0x365F86, cornerRadius = 8 },
                hoverStyle = { background = 0x477FB5 },
                pressedStyle = { background = 0x315F8F },
            }),
        },
    })
end
```

尺寸接受有限非负数字、`auto` 或 `fill`；线性布局支持数值或四边结构的 `padding`、`gap`、
`flexBasis/flexGrow/flexShrink`、`alignItems/alignSelf` 和 `justifyContent`。`row/column`
还可在探测 `view.flex.layout` 后使用
`flexDirection="row"|"rowReverse"|"column"|"columnReverse"` 覆盖构造器默认主轴，
以 `flexWrap="wrap"|"wrapReverse"` 按可用主轴空间分行，并用
`alignContent="start"|"center"|"end"|"stretch"|"spaceBetween"|"spaceAround"|"spaceEvenly"`
分配多行交叉轴空间。`justifyContent` 同样支持三种 space 分布。每行独立执行 grow/shrink
和 justify；reverse 只反转布局主轴或交叉轴起点，声明、绘制、命中、键盘和 UIA 顺序仍保持
组件给出的逻辑顺序。`flexBasis`
接受 0–4096 数值或 `auto`，先确定主轴基础外尺寸；正剩余空间按非负 `flexGrow` 分配，
空间不足时按 `flexShrink × basis` 收缩并重新分配触及 `minWidth/minHeight` 后的溢出。
`flexShrink` 默认 1，设为 0 可保持基础尺寸；`fill` 在未写 grow 时继续隐含 grow=1。
上述完整行为需探测 `view.flex.sizing`。文本支持 `fontSize`、`bold`、
`textAlign`；基础样式支持 RGB 前景/背景/边框、边框宽度、圆角、0–1 opacity 及
hover/pressed 覆盖。按钮 `action` 是 click 简写；events 还支持 pointer enter/leave/
down/up、doubleClick 和 contextMenu，动作通过 `event.kind == "action"` 投递。
以下合并规则适用于浮层以外的入口。浮层内始终只显示作者项目，详见“独立悬浮层”。
`contextMenu` 动作默认 `scope="element"`：命中后菜单只显示该元素返回的操作，不混入组件
设置、悬浮和移除等总菜单，但宿主会固定追加“打开组件面板”入口，确保组件总菜单始终可达。
组件总菜单应显式写 `{ id="component.menu", scope="component" }`。只要当前 surface 的任意启用
region 声明过该作用域，其返回项就会注册到整个组件表面，并与组件设置、悬浮和移除等宿主项目
合并；它不要求声明 region 的几何范围覆盖右键位置。元素菜单仍优先于组件菜单，从元素菜单选择
“打开组件面板”时则忽略元素绑定，直接使用该 surface 已注册的组件菜单。面向具体目标的操作应
使用默认的 `scope="element"`；同一 surface 重复声明组件作用域时应使用同一个稳定绑定。

事件名称和节点适用性由宿主公共契约固定，未知名称会拒绝整棵 scene，而不是被静默忽略：

| 事件 | 可声明节点 | 主要负载 |
|---|---|---|
| `pointerEnter/Leave/Down/Move/Up` | 任意节点 | `targetKey`、局部 `x/y`、指针按钮与修饰键；move 需 `view.pointer.events` |
| `click/doubleClick/contextMenu` | 任意节点 | `targetKey`、`source`、点击次数或菜单目标 |
| `wheel` | 任意节点 | `targetKey`、`delta`、修饰键；需 `view.pointer.events` |
| `keyDown/keyUp` | 运行时实际可聚焦的节点 | `key`、`virtualKey`、`repeat`、修饰键；需 `view.keyboard.events` |
| `change` | 输入、选择、滑块、日历和声明了 selection 的集合 | 原值及宿主建议的新值/选择；组件仍负责写回 model |
| `selectionChange` | `textInput/textArea/searchBox` | UTF-8 字节边界的 `previousSelection/selection` |
| `focus/blur/submit` | `textInput/textArea/searchBox/numberInput` | `targetKey`、`source`；submit 同时携带当前文本或数值 |
| `scrollEnd` | `scroll/virtualList/virtualGrid` | `targetKey`、`source` 与已提交的滚动状态；需 `view.scroll.events` |

表中“任意节点”只表示类型级适用性；事件仍受可见、命中、enabled、焦点、feature probe 和
可信手势规则约束。例如没有实际焦点的节点不会收到 key 事件，selectionMode 为 none 的集合也
不会产生 change。所有事件动作继续使用 `SnowInteractionAction`，不能保存 Lua 闭包或取消宿主默认行为。

探测 `view.textGlow` 后，普通 `text` 可用 `glowRadius`（0–128 布局单位）绘制八方向
偏移的发光字形。正值只绘制发光副本，正文可由独立 `text` 绘制。副本沿用该节点的前景色、
透明度和变换。省略或传 0 时照常绘制文字。宿主可缓存发光位图，资源不可用时直接绘制副本。

探测 `view.text.flow` 后，普通 `text`、按钮/链接等 label 节点和 `styledText` 可使用
`textWrap="noWrap|wrap"`、`maxLines=0..64`、`overflowText="clip|ellipsis"` 和
`verticalAlign="start|center|end"`。普通文本/label 默认 noWrap+ellipsis，styledText 为保持
多段正文语义默认 wrap+clip；两者默认垂直居中。宿主在同一个 DirectWrite layout 中应用
换行、行数高度门限、字符级省略和文本块偏移，最终绘制仍受节点 frame 裁剪。

省略号是显式可选行为：短计时、金额或计数等必须完整显示的单行文本可设置
`overflowText="clip"`，并以 `width="auto"`、足以容纳完整内容的 `minWidth` 和
`flexShrink=0` 保留其布局宽度；直接父栏在会参与 flex 收缩时也应保留对应 `minWidth`。
`minWidth` 扩展的是节点布局框，不会扩大桌面组件表面，因此组件仍需从相邻栏重新分配空间，
并在极限尺寸下降低字号或切换布局。长标题和任意本地化正文不应强制扩宽，应继续使用换行或
ellipsis。

探测 `view.text.typography` 后，上述文本与 label 节点还可使用 100–900、步长 100 的
`fontWeight`、`fontStyle="normal|italic"`、1–1024 的统一 `lineHeight` 和 -64–256 的
`letterSpacing`。显式 fontWeight 优先于兼容属性 `bold`；lineHeight 同时参与固有高度和
DirectWrite 行距，letterSpacing 同时参与近似固有宽度与 TextLayout1 字符间距。该 feature
不改变宿主文本编辑器的输入、选择或 IME 度量，输入控件排版将在对应控件契约中单独开放。

探测 `view.text.locale` 后，text/styledText、输入、select 和带文字标签的节点可使用
`locale` 与 `textDirection="auto|ltr|rtl"`。locale 必须是最长 85 字节、以连字符分隔的
BCP 47 标签；空值继承宿主语言。auto 先按首个强方向字符确定段落方向，没有强字符时再按
locale 决定。LTR/RTL 会同时影响 DirectWrite shaping、start/end 对齐、select 指示器、
radio/checkbox/toggle 的标签与控件相对位置；方向不会反转声明、Tab 或 UIA 子节点顺序。

探测 `view.tooltip` 后，任意声明式节点可设置最多 4096 UTF-8 字节的字符串 `tooltip`；探测
`view.tooltip.rich` 后可改用 `{title?, text}`，标题最多 256 字节，正文必填、非空且最多 4096 字节。
宿主会为只有提示而没有 action 的节点创建裁剪命中区，在元素 hover 时将提示限制在组件 surface
内并绘制于 select 与输入覆盖层之上；标题使用宿主强调字重。两种形式都不创建 HWND、不执行
markup，也不调用 Lua 回调。标题与正文同时作为 UI Automation HelpText 的后备值，输入节点存在
`validationMessage` 时以后者优先。
提示不得承载秘密、命令或必须常驻可见的说明；这些内容应使用正常文本节点或宿主 panel。

`toggle` 和 `checkbox` 是受控选择控件：必须提供非空 `label`、显式 `checked`，以及
`action` 简写或 `events.change`；不得绑定 `events.click`。指针完成一次有效点击时，宿主
投递 `event.action == "change"`，并附带当前 `previousChecked` 与建议的新值 `checked`。
宿主不会替组件修改或持久化状态；组件应在 `event` 中更新自己的 model/storage 并调用
`widget.invalidate()`，下一棵树仍以组件提供的 `checked` 为准。`checkedStyle` 先于
`hoverStyle/pressedStyle/focusStyle` 合并，`disabledStyle` 最后覆盖其他状态样式；未声明
`focusStyle` 时宿主仍提供可见焦点轮廓。轨道、勾选标记、hover、pressed、focus 和元素命中
均由宿主实时绘制；两类控件也支持各自的 `contextMenu`。探测
`view.keyboardNavigation.basic` 后，Enter/空格会生成同样的受控 change 建议。基础
UI Automation 输出已开放，深层虚拟化与全部 Pattern/事件仍按升级计划继续补齐。

探测 `view.checkbox.indeterminate` 后，checkbox 可在 `checked=false` 时声明受控
`indeterminate=true`。宿主绘制横线混合态，指针、键盘或 UI Automation 激活都会建议
`checked=true, indeterminate=false`，事件同时带 `previousIndeterminate/indeterminate`；
宿主仍不写回状态。`checked=true` 与 `indeterminate=true` 同时出现会拒绝整棵树。

探测 `view.state.selected` 后，任意节点可声明受控 `selected` 和 `selectedStyle`；样式在
checked、hover、pressed、validation、focus、disabled 之前合并。带 SelectionItem 契约的
`listItem/slotItem` 还会向 UI Automation 暴露选中值，其他普通节点只获得视觉状态。
月历日期格继续复用 `selectedStyle`，但其日期选择仍由 `selectedDate` 控制。

`widget.context().focused` 在宿主管理的文本输入或任一可聚焦声明式元素取得键盘/UIA
焦点时为 `true`，不再只表示文本编辑状态。

```lua
view.toggle({
    key = "notifications",
    label = "Notifications",
    checked = model.notifications,
    action = { id = "notifications.change" },
    checkedStyle = { background = 0x4C9AFF },
})
```

`link` 要求非空 `label` 和 click action，宿主使用链接语义、手型光标、强调色与下划线
实时绘制，并支持 hover/pressed 样式和元素级 `contextMenu`。`radioGroup` 与 `slider` 同样是
受控控件，必须使用 `action` 简写或 `events.change`，不得绑定 `events.click`。单选组要求
显式 `selectedValue`（空字符串表示未选择）以及 1–64 个 `{ key, value, label, enabled? }`
选项，key/value 在组内唯一；每个选项都有独立的 `<group-key>/<option-key>` 命中区、
radio 语义、hover/pressed/checked 绘制和右键菜单目标。选中选项时 action 事件附带
`previousSelection/selection`，宿主不写回选中值。

`slider` 要求显式 `value` 和 `accessibility.label`，支持 `min/max/step`（默认
0/1/0.01）及水平/垂直方向。鼠标左键按下后由宿主捕获拖动，持续投递 step 对齐且限制在
范围内的 `previousControlValue/controlValue`；右键只用于菜单，不改变数值。组件收到建议值
后仍需更新自己的 model/storage 并调用 `widget.invalidate()`。这三个节点对应
`view.actionControls`；探测 `view.keyboardNavigation.basic` 后，单选项可用 Enter/空格选择，
滑块可用左/下减一档、右/上加一档。UI Automation 已输出单选项的 SelectionItem、父组的
Selection，以及滑块的 RangeValue Pattern；辅助技术动作仍要求组件处理建议值并回写受控状态。

```lua
view.radioGroup({
    key = "density",
    selectedValue = model.density,
    options = {
        { key = "comfortable", value = "comfortable", label = "Comfortable" },
        { key = "compact", value = "compact", label = "Compact" },
    },
    action = { id = "density.change" },
})

view.slider({
    key = "volume",
    value = model.volume,
    min = 0,
    max = 100,
    step = 5,
    action = { id = "volume.change" },
    accessibility = { label = "Volume" },
})
```

`view.inputControls` 的五类节点都是声明式受控控件。`textInput/textArea/searchBox`
必须提供字符串 `value`，`numberInput` 必须提供有限数值 `value/min/max/step`，四类输入
都要求 `action` 简写或 `events.change` 和 `accessibility.label`，不得绑定 `events.click`。
宿主复用同一套键盘、选择、剪贴板代理和 IME 编辑器：聚焦期间宿主持有编辑缓冲，
`change` 通过 `previousText/text` 只报告建议值；组件更新 model 后下一棵树才成为权威值，
Lua 不会获得剪贴板内容或原生句柄。`liveUpdate=false` 将 change 延迟到提交，Escape 在
实时模式下用 `cancelled=true` 建议恢复初始值。`focus/blur/submit` 为可选动作；单行 Enter
提交，`textArea` Enter 换行而 Ctrl+Enter 提交。`numberInput` 的上下方向键按 step 调整，
文本是完整且位于范围内的数字时，change 还带 `numberValid=true` 和 `controlValue`。
支持 `view.textArea.largeValue` 时，`view.textArea` 可显式设置 `maxBytes` 至
262144。设置值超过 4096 后，控件的 `value` 使用全树独立的 256 KiB 多行编辑额度。
默认值和其他输入控件的额度沿用原有规则。兼容旧宿主时先检测该 feature。
探测 `view.keyboardNavigation.basic` 后，Tab/Shift+Tab 可在这些输入与同树其他可操作元素
之间循环；进入输入后仍由上述宿主编辑器处理文本键、选择、IME 和提交。

探测 `view.input.selection` 后，`textInput/textArea/searchBox` 可声明
`selection = { start = 0, finish = 0 }`。`start/finish` 是从 0 开始、左闭右开的 UTF-8
字节偏移，必须位于当前 `value` 的码点边界且满足 `start <= finish`；不能把 Lua 字符串的
字节偏移与 Windows 编辑器内部 UTF-16 单元混用。声明 selection 时必须同时声明
`events.selectionChange`，并且不能再使用一次性的 `selectAll`。键盘或指针只改变选区时，
动作事件携带 `previousSelection/selection`；发生文本 change 时，change 事件也携带编辑后的
`selection`。组件应把建议范围写回自身 model 并 invalidate，宿主只在聚焦编辑期间保存草稿，
不会替组件持久化选区。

```lua
view.textInput({
    key = "title",
    value = model.title,
    selection = model.titleSelection,
    events = {
        change = { id = "title.change" },
        selectionChange = { id = "title.selection" },
    },
    accessibility = { label = "Title" },
})
```

探测 `view.input.required` 后，textInput/textArea/searchBox/numberInput/select 可声明
`required=true`。它会映射为 UI Automation 的 IsRequiredForForm，方便辅助技术理解表单，
但不会自行校验、阻止提交或生成错误文案；组件仍应显式维护 `validationState`、
`validationMessage` 与可见提示。

```lua
view.searchBox({
    key = "query",
    value = model.query,
    placeholder = "Search",
    maxBytes = 256,
    action = { id = "query.change" },
    events = { submit = { id = "query.submit" } },
    accessibility = { label = "Search" },
})
```

`select` 需要 `selectedValue`、1–64 个稳定选项、`events.change`（可用 `action` 简写）、
`events.click` 和 `accessibility.label`。展开状态同样由组件通过 `expanded` 控制：触发区 click
报告 `previousExpanded/expanded`，展开后每个 `<select-key>/<option-key>` 选项 change 报告
`previousSelection/selection`。宿主在组件内表面顶层绘制选项并优先命中，不调用阻塞式系统
菜单；组件收到 click/change 后应更新 model 并 invalidate。选项层在当前组件表面内选择
空间较大的一侧展开，最多显示五项；更多选项可在选项层内滚动，点击优先于下层输入框。
选项层不受父滚动视口裁剪，但仍限制在组件表面内。跨组件表面的通用 popover 属于后续
宿主 surface API。

`textInput/textArea/searchBox/numberInput` 可设置 `readOnly=true`。只读输入仍可获得焦点、
移动光标、选择并复制文字，也可触发 focus/blur/submit；宿主会拒绝键入、IME 提交、粘贴、
剪切删除、退格/Delete、数字方向键步进以及 UI Automation SetValue。只读输入不要求
`action/events.change`，即使作者提供也不会因用户编辑触发。`enabled=false` 仍表示完全禁用，
与只读语义不同。对应能力包含在 `view.inputControls`。

上述五类输入/选择节点还支持 `validationState="none|info|success|warning|error"`、
`validationMessage` 和 `validationStyle`。非 `none` 状态会在 pressed 之后、focus/disabled 之前
叠加校验样式；未提供校验边框时，宿主按状态提供蓝/绿/黄/红边框和至少 1.5 逻辑像素宽度。
`validationMessage` 受单节点及整树文本配额限制，并通过 UI Automation HelpText 暴露；如果信息
需要持续可见，组件仍应显式渲染相邻 `text`，不能只依靠颜色或辅助技术。校验状态是受控显示
属性，不会替组件阻止 change、修改 model 或写入存储。

`view.keyboardNavigation.basic` 作用于桌面 surface 中当前唯一选中的 Lua 组件，以及当前活动的
panel surface。宿主按照对应 surface 最后一棵成功提交的交互树顺序收集启用的可点击节点、
受控控件和文本输入：Tab/Shift+Tab 循环焦点，
方向键按元素几何位置移动焦点，Enter/空格激活按钮、链接、选择控件等，Escape 清除焦点；滑块
用左/下减一档、右/上加一档。键盘激活仍投递普通 action/change 事件，但带
`source="keyboard"` 和可信手势标记。鼠标点击可操作元素也会同步宿主
焦点，但不会叠加键盘式蓝色焦点框；指针反馈应使用 hover/pressed/selected 样式。文本
输入仍显示编辑焦点，键盘、访问键、程序化聚焦和辅助技术焦点也继续显示宿主焦点轮廓。
桌面逻辑槽位继续在这一焦点序列中使用 `Alt+方向键` 重排和 Delete 移除；panel
不开放这组宿主槽位操作。该基础 feature 不承诺任意键绑定。

探测 `view.keyboard.accessKey` 后，拥有单一直接交互目标的可聚焦节点可声明
`accessKey="A"`（一个 ASCII 字母或数字）和可选 `acceleratorText="Ctrl+R"`。
访问键在同一棵提交树内大小写不敏感且必须唯一；活动 panel/dialog/popover 优先于桌面，
桌面仍要求该 Lua 组件是唯一选中组件。`Alt+访问键` 会把焦点移到目标：文本/数字输入和 slider
只聚焦，按钮、链接、toggle/checkbox、select、listItem/slotItem 等则复用既有 click/change
受控语义激活，并以 `source="accessKey"` 作为可信键盘手势。按住按键的重复消息不会再次激活。
radioGroup、monthCalendar 等一个节点生成多个交互子项的控件不接受父级访问键，避免一个键对应
多个目标。宿主通过 UI Automation `AccessKey` 暴露 `Alt+A`；`acceleratorText` 只进入
`AcceleratorKey`，用于描述组件已经通过其他机制实现的快捷键，不注册系统或全局热键。
两个字段都不要求权限，辅助 surface 关闭、组件取消选择或节点 disabled 后不会响应。

探测 `view.keyboard.events` 后，可聚焦节点可声明 `events.keyDown/keyUp`。事件仅投递给桌面
surface 中当前唯一选中 Lua 组件或活动 panel surface 的当前聚焦元素，包含稳定符号名 `key`、Windows
`virtualKey`、`repeat`、`ctrlKey/shiftKey/altKey`、`targetKey`、`source="keyboard"` 和
可信手势。宿主在按下时记录目标，因此普通重渲染或 Escape 清焦后仍会把对应 keyUp 配对到
原元素；窗口失焦时清空未完成配对。该观察事件不能返回 handled、取消 Enter/空格默认激活，
也不能阻止 SnowDesktop 管理快捷键。它不是字符输入接口：文本、输入法组合和剪贴板结果仍只
通过宿主输入控件及其 change/selectionChange 契约处理。

探测 `view.pointer.events` 后，任意可命中的声明式节点可声明 `events.pointerMove/wheel`。
`pointerMove` 只在指针位于该元素或其捕获仍有效时高频投递；没有绑定时 hover/pressed 继续由
宿主重绘，不执行 Lua。`wheel` 带原始 `delta` 和可信手势；scroll/virtual collection 即使先由
宿主移动内容，也会向自身显式 wheel action 投递，事件不能阻止、回滚或替代宿主滚动。

探测 `interaction.pointerCapture` 后，非宿主输入/select 节点可设置 `capturePointer=true`，并且必须
绑定 `pointerMove` 或 `pointerUp`。主指针在该稳定 key 上按下后，即使移出元素或组件边界，move/up
仍投递给原目标；移出后不会合成 click。释放按键、目标从成功 scene 消失、surface 关闭、窗口失焦、
系统取消捕获、组件卸载或授权导致实例停用都会终止捕获。该能力不允许 Lua 捕获全局输入，也不改变
hover 命中；连续按压 30 秒后宿主也会停止捕获路由。宿主 slider 原有拖动语义不要求作者重复声明。

探测 `view.keyboardNavigation.order` 后，任意有语义的节点可声明 `focusable`，并在实际可聚焦时
声明 `tabIndex=-1..32767`。`focusable=false` 同时退出鼠标、键盘和 UI Automation 焦点；
`tabIndex=-1` 仍允许鼠标/UIA 聚焦，但不进入 Tab 和方向键遍历；正数按升序排在默认 0 的文档
顺序之前，同值保持声明顺序。把原本不可聚焦的节点设为 true 时必须有可访问名称，spacer 等
无语义节点不能被提升。该属性只改变焦点参与和遍历；只有单独探测
`view.keyboard.events` 并声明动作时才观察按键，且不会改变绘制/UIA 阅读顺序。

`grid` 是行优先的均匀网格容器，必须提供 1–64 的整数 `columns`；每列等宽，
`columnGap/rowGap` 分别控制水平和垂直间距，未提供时回退到 `gap`。隐藏子节点不占格，
其余子节点保持原顺序，现有 `alignItems/alignSelf` 控制格内拉伸或对齐，
`justifyContent` 控制整组行在纵向剩余空间中的位置。对应 feature 为
`view.grid.uniform`。探测 `view.grid.tracks` 后，`grid/gridList.columns` 也可改为 1–64 项数组：
数字是固定逻辑尺寸，`"auto"` 取已声明子项的固有尺寸，`{fr=n}` 按正权重分配剩余空间，
`{min=n,max=...}` 的 max 可为不小于 min 的固定值、`"auto"` 或 `{fr=n}`。可选 `rows`
接受同一数组，也可用整数创建对应数量的 auto 行；内容需要的后续隐式行仍为 auto。
固定轨和内容下限可以溢出容器，是否裁剪由 `overflow` 决定。`virtualGrid` 为保证固定行高的
范围计算，仍只接受整数等宽 columns，也不接受 rows。
`view.grid.placement` 另允许 `grid` 和 `gridList` 的直接子节点使用
1-based `gridColumn/gridRow`，以及 1 到 64 的 `columnSpan/rowSpan`；只指定一个坐标时，
另一轴以及完全未指定的子项按声明顺序在首个可用位置行优先放置。显式格位重叠、跨度越过
列边界或第 64 行会拒绝整棵树，不会覆盖已有子项。该 feature 仍不包含 fixed/auto/fr/minmax
任意嵌套 track 函数、瀑布流或自动虚拟化；需要这些能力时不得假设基础 `grid` 会静默模拟。

`flow` 按子节点原顺序从左到右放置，当前行剩余宽度不足时整体换到下一行；隐藏子节点
不占位置，单个超宽子节点钳制到内容区宽度。`columnGap/rowGap` 独立控制项间距与行间距，
未提供时回退到 `gap`；`justifyContent` 分别作用于每一行的横向剩余空间，
`alignItems/alignSelf` 控制行内纵向对齐。自动高度采用“每项单独一行”的保守固有高度，
避免测量阶段因未知最终宽度截断换行内容；在固定或 fill 高度中，超出的行高会按可用高度
收缩。对应 feature 为 `view.flow.wrap`，不包含纵向 flow、masonry、滚动或虚拟化。

`scroll` 是宿主管理的有界滚动视口，只允许一个子节点且该节点必须可见（额外隐藏节点也会
拒绝）；默认纵向，也可使用
`orientation="horizontal"`。宿主测量完整内容、按实例和稳定 key 保存偏移、处理滚轮/
触控板 wheel、钳制到内容边界、移动子树并同时裁剪绘制和元素命中。滚出视口的按钮或
列表项不能 hover、点击或打开右键菜单。`showScrollbar=false` 可隐藏宿主滚动条，但不会
关闭滚动。每棵树最多 32 个 scroll，单轴内容 extent 最大 1,000,000 逻辑单位；该能力
对应 feature `view.scroll`，当前不提供 Lua 自绘滚动条、惯性动画或滚动链；
Windows UI Automation Scroll Pattern 可以通过同一宿主滚动状态移动视口，但不会获得可信手势。
探测 `view.scroll.initialTarget` 后，普通 `scroll` 可用 `initialScrollKey` 在该 surface
第一次成功接收此容器稳定 key 时，以 nearest 语义显示一个可见后代；`virtualList/virtualGrid`
则用 1-based `initialScrollIndex` 定位固定或估算高度项目。初始定位只在宿主尚无该 key 的偏移时计算，
即使结果为 0 也会建立状态；后续重渲染、属性变化和组件主动滚动都不会覆盖用户位置。
目标后代不存在、被 hidden/collapsed，或虚拟索引越界时，首次候选 scene 会按事务语义拒绝。
虚拟集合首帧还必须把同一个 `initialScrollIndex` 传给 `view.virtualRange()`，使 Lua 实体化目标
附近的连续窗口；如果 loadingContent 正在显示，宿主会把定位延后到项目内容首次成功提交。
探测 `view.scroll.events` 后，`scroll/virtualList/virtualGrid` 可声明 `events.scrollEnd`；滚轮或
UIA 滚动从末端之前首次到达最大偏移时投递一次 action，离开末端后可再次触发。没有可滚动范围、
已位于末端的重复输入和渲染时偏移钳制不会重复投递；UIA 来源为 `accessibility` 且不携带可信手势。
探测 `view.scroll.programmatic` 后，action/event/schedule 等非渲染回调可调用
`view.scrollTo(key, offset)` 或 `view.scrollBy(key, delta)`；宿主按当前已提交 scroll/virtual
节点范围钳制并返回 `{offset,maximum,changed}`。`view.scrollToIndex(key,index,alignment?)`
接受已提交的固定主轴尺寸 `virtualList/virtualGrid` 以及可变行高 `virtualList`，使用 1-based 全局索引和
`nearest/start/center/end` 对齐。三个函数都禁止在 `view()`/`render()` 中改变偏移，未知 key
返回 `scrollTargetNotFound`，索引越界返回 `indexOutOfRange`，且不会产生可信用户手势。

`list` 是默认纵向的有界集合；探测 `view.collection.orientation` 后可声明
`orientation="horizontal"|"vertical"`，横向会同时改变固有尺寸、basis/grow/shrink 分配和条目
位置，但声明、键盘与语义顺序保持不变。`gridList` 是要求 `columns=1..64` 的行优先等宽集合；两者的直接
子节点必须全部是 `listItem`。每个 `listItem` 要求全树唯一稳定 key、只含一个可见内容子节点
（额外隐藏节点也会拒绝）和 `accessibility.label`，可以使用 `action`/`events.click`、doubleClick、pointer 状态与
独立 contextMenu；宿主默认赋予 `listitem` 语义。一个树最多 256 个 listItem，仍受 512
总节点和 256 交互区域上限约束。对应 feature 为 `view.collection.basic`。这是非虚拟化
基础集合；大量或远程分页数据应使用下述 `virtualList/virtualGrid`，不能通过超配额树模拟。
`gridList/virtualGrid` 不接受 orientation；`virtualList` 只有探测
`view.collection.virtual.orientation` 后才能使用下述横向模型，横向 estimatedItemSize 还必须同时
探测 `view.collection.virtual.variableExtent`。

探测 `view.collection.stickyHeaders` 后，纵向 eager `list` 的直接 `listItem` 可声明
`sticky=true`。当该 list 位于纵向 `scroll` 内时，宿主把已经越过视口顶部的最近标题固定在
scroll content 顶部；下一个 sticky 项会把前一个标题向上推出，最后一个标题也不会越过所属
list 的底部。固定后的绘制、裁剪、元素命中、右键菜单和 UIA 几何共用同一个 scene frame，
标题会排在普通条目之上，但声明与语义顺序不改变。横向 list、gridList 和 virtual collection
会原子拒绝 sticky；virtualList 的分组标题使用独立的
`view.collection.virtual.stickyHeaders` 契约，不能直接给虚拟 listItem 设置 sticky。

探测 `view.collection.selection` 后，四种集合容器都可声明
`selectionMode="none"|"single"|"multiple"` 和受控 `selectedKeys`。非虚拟集合的键必须
对应直接 `listItem`，虚拟集合则允许保留当前窗口外的逻辑项键；键必须唯一，single 最多一个，
none 不接受任何键。single/multiple 要求在集合容器声明 `events.change`。宿主把选择状态统一
应用到条目的 `selectedStyle`、键盘/指针命中和 UIA Selection/SelectionItem，并在 action 事件
中返回 `previousSelectedKeys/selectedKeys`；Lua 必须更新 model 并重新提交，宿主不自行持久化。
选择集合的条目不能再声明 click/change，单击和 Enter/Space 留给选择；需要打开条目时使用
`doubleClick` 或条目内独立按钮，contextMenu 仍保持元素级目标。多选的辅助技术 Add/Remove
操作也只产生同一种受控建议。

```lua
view.list({
    key = "messages",
    selectionMode = "multiple",
    selectedKeys = model.selectedKeys,
    events = { change = { id = "messages.select" } },
    children = items,
})
```

探测 `view.collection.contentStates` 后，集合可声明单个 `emptyContent` 和
`loadingContent` 节点。非忙且 eager children 为空、或 virtual `itemCount=0` 时，宿主用
emptyContent 替代项目；`busy=true` 且提供 loadingContent 时，无论已有项目与否都原子切到
loadingContent。替代节点按集合 content box 布局并经过同一绘制、命中、键盘和语义树，不再
出现视觉空白但旧项目仍可点击的状态。virtual 替代态的滚动范围归零；loading 可保留受控
selectedKeys，empty 必须清空选择。没有提供对应替代节点时宿主保留作者提交的普通 children，
不会擅自生成或本地化状态文字。通用 `busy` 可通过 `view.state.busy` 探测，并以
UI Automation `busy=true` 语义暴露；它本身不会禁用控件或启动隐式逐帧动画。

```lua
view.virtualList({
    key = "results",
    height = "fill",
    itemCount = model.total,
    itemExtent = 44,
    firstIndex = range.firstIndex,
    busy = model.loading,
    loadingContent = view.text({ key = "loading", text = l10n.tr("loading") }),
    emptyContent = view.text({ key = "empty", text = l10n.tr("noResults") }),
    children = items,
})
```

```lua
view.scroll({
    key = "feed-scroll",
    height = "fill",
    children = {
        view.list({
            key = "feed",
            gap = 6,
            children = {
                view.listItem({
                    key = "article:" .. article.id,
                    action = { id = "article.open",
                        value = { articleId = article.id } },
                    events = { contextMenu = { id = "article.menu",
                        value = { articleId = article.id } } },
                    accessibility = { label = article.title },
                    children = {
                        view.text({ key = "title:" .. article.id,
                            text = article.title }),
                    },
                }),
            },
        }),
    },
})
```

`virtualList` 和 `virtualGrid` 默认是固定行高的纵向虚拟集合，对应 feature
`view.collection.virtual`。Lua 先用 `view.virtualRange()` 查询当前宿主滚动位置需要实体化的
1-based 闭区间，只为该区间创建连续 `listItem`；再把同一 `key/itemCount/itemExtent/
rowGap/columns/overscan`、返回的 `firstIndex` 和窗口 children 提交给虚拟节点。宿主按全局
索引布局这些项、使用完整逻辑 itemCount 计算滚动范围，并验证提交窗口覆盖真实可见行；
窗口缺项会拒绝整棵树，不能显示错误但可点击的空洞。

```lua
local itemExtent = 44
local rowGap = 4
local viewportExtent = math.max(1, context.layoutSize.height)
local initialScrollIndex = #articles > 0
    and math.min(#articles, math.max(1, model.initialArticleIndex or 1)) or nil
local range = view.virtualRange({
    key = "feed-virtual",
    itemCount = #articles,
    itemExtent = itemExtent,
    viewportExtent = viewportExtent,
    rowGap = rowGap,
    overscan = 2,
    initialScrollIndex = initialScrollIndex,
})
local children = {}
if range.firstIndex > 0 then
    for index = range.firstIndex, range.lastIndex do
        local article = articles[index]
        children[#children + 1] = view.listItem({
            key = "article:" .. article.id,
            action = { id = "article.open", value = { index = index } },
            accessibility = { label = article.title },
            children = {
                view.text({ key = "title:" .. article.id,
                    text = article.title }),
            },
        })
    end
end
return view.virtualList({
    key = "feed-virtual",
    height = "fill",
    itemCount = #articles,
    itemExtent = itemExtent,
    firstIndex = range.firstIndex,
    rowGap = rowGap,
    overscan = 2,
    initialScrollIndex = initialScrollIndex,
    children = children,
})
```

`virtualGrid` 另要求 `columns=1..64`，`view.virtualRange` 必须收到同一 columns；
`itemExtent` 表示行高而不是单格宽度。虚拟集合最多表示 1,000,000 项，但总逻辑 extent
仍不得超过 1,000,000；每帧最多实体化 128 项，overscan 为 0–16 行，空集合使用
`firstIndex=0` 和空 children。虚拟节点必须有固定或 fill 高度，`viewportExtent` 是扣除
节点 padding 后的实际内容高度。

探测 `view.collection.virtual.orientation` 后，`virtualList` 可声明
`orientation="horizontal"`。固定尺寸时 `itemExtent` 表示单项宽度；探测
`view.collection.virtual.variableExtent` 后也可用 `estimatedItemSize` 估算并测量单项宽度。主轴间隔
使用 `columnGap`，节点必须有 fixed/fill 宽度；`view.virtualRange` 必须收到相同 orientation、
尺寸参数和 columnGap，
且 `viewportExtent` 改为扣除 padding 后的内容宽度。宿主在 x 轴完成窗口布局、裁剪、滚轮、
滚动条和 `scrollToIndex`。横向虚拟列表只允许 `columns=1`，不接受 `rowGap` 或
section/sticky header；`virtualGrid` 仍固定纵向。

探测 `view.collection.virtual.variableExtent` 后，`virtualList` 可用正数
`estimatedItemSize` 替代 `itemExtent`。`view.virtualRange` 必须传入同一个 estimate、
`layoutRevision`、主轴 gap 和 overscan；宿主先以 estimate 计算首帧范围，成功 scene 布局后测量
当前连续 `listItem` 窗口的高度（纵向）或宽度（横向），最多为每个容器缓存 4096 个 1-based
索引尺寸，并触发下一次合并重绘。缓存修正内容主轴总长度和后续范围，且以修正前第一个可见项为
锚点同步调整偏移，避免测得前方项目后
让当前内容跳动。测量缓存只在整棵候选 scene 成功后提交；失败 scene 不污染后续范围。
当项目顺序、字体、尺寸策略或其他会改变主轴尺寸的 model 内容变化时，作者必须递增非负
`layoutRevision`，宿主会原子丢弃旧代测量；itemCount、estimate、主轴 gap 或 orientation 变化也会
自动换代。
固定和估算尺寸不可同时声明，`virtualGrid` 仍只接受固定 `itemExtent`。

```lua
local estimate = 48
local revision = model.feedLayoutRevision
local range = view.virtualRange({
    key = "variable-feed",
    itemCount = #articles,
    estimatedItemSize = estimate,
    layoutRevision = revision,
    viewportExtent = viewportExtent,
    rowGap = 4,
    overscan = 3,
})
-- 只创建 range.firstIndex..range.lastIndex 的连续 listItem。
return view.virtualList({
    key = "variable-feed",
    height = "fill",
    itemCount = #articles,
    estimatedItemSize = estimate,
    layoutRevision = revision,
    firstIndex = range.firstIndex,
    rowGap = 4,
    overscan = 3,
    children = items,
})
```

探测 `view.collection.virtual.stickyHeaders` 后，`virtualList` 可把最多 4096 个已排序、唯一且
位于 `1..itemCount` 的全局索引同时作为 `sectionHeaderIndices` 传给 `view.virtualRange()` 和
virtualList 节点。范围结果的可选 `stickyHeaderIndex` 是当前首个可见项所属的最近分组标题。
当它小于 `range.firstIndex` 时，Lua 必须先创建这个标题的一个额外 `listItem`，再按原顺序创建
`range.firstIndex..range.lastIndex` 的连续窗口；标题已经位于窗口内时不得重复创建。节点的
`children`、`firstIndex`、`sectionHeaderIndices` 和 `stickyHeaderIndex` 会被宿主联合校验，额外标题
不占 128 项连续窗口配额。固定和可变行高 virtualList 共用这一契约；下一个已实体化分组标题会
推出当前标题，呈现后的绘制、命中、右键菜单与 UIA 几何保持一致。

```lua
local sectionHeaders = { 1, 8, 19 }
local range = view.virtualRange({
    key = "grouped-feed",
    itemCount = #articles,
    itemExtent = 44,
    viewportExtent = viewportExtent,
    overscan = 2,
    sectionHeaderIndices = sectionHeaders,
})
local children = {}
if range.stickyHeaderIndex and
        range.stickyHeaderIndex < range.firstIndex then
    children[#children + 1] = makeItem(range.stickyHeaderIndex)
end
for index = range.firstIndex, range.lastIndex do
    children[#children + 1] = makeItem(index)
end
return view.virtualList({
    key = "grouped-feed",
    height = "fill",
    itemCount = #articles,
    itemExtent = 44,
    firstIndex = range.firstIndex,
    sectionHeaderIndices = sectionHeaders,
    stickyHeaderIndex = range.stickyHeaderIndex,
    children = children,
})
```

当前仍不支持横向 virtualGrid、可变行高 virtualGrid、横向 sticky header、未实体化项目的
UIA VirtualizedItem，
或保留已回收项的 Lua 局部状态；固定与可变列表的程序化定位由 `view.scroll.programmatic` 提供，
稳定状态应放在 model/state 并以 item key 索引。

`shape` 支持 rectangle、roundedRectangle、circle 和 ellipse；填充与描边来自 style。
`image` 的 `source` 只接受入口加载期间创建的 `resource.image()` 句柄，必须显式提供
`alt`（装饰图片使用空字符串），支持 `fill/contain/cover/none` fit、
`start/center/end` alignment 和 `nearest/linear` interpolation；对应 feature 为
`view.image`。图片节点的 `style.cornerRadius` 同时裁切位图内容和节点表面；半径最大按
节点短边的一半处理，因此可用正方形节点和半边长半径显示圆形图片。

`view.imageSpin` 为 `image` 提供可选 `spinSpeed`，单位为顺时针度每秒，范围 0–360。
使用前探测 `widget.hasFeature("view.imageSpin")`。宿主将首个符合条件的圆形装饰图片放在
组件表面之上的独立视觉层，旋转由桌面合成器推进。节点应为正方形，圆角为边长的一半，
图片铺满节点且位于组件内部，使用普通无色调图片并避免祖先裁剪、缩放或旋转。避免用
该层遮盖其他前景内容。`0` 暂停当前角度，隐藏或更换表面后可从初始角度恢复。减少动态效果、
预览、弹窗及无法提供独立合成层的场景使用静止呈现。旧宿主按原先的 `transform.rotate` 路径处理。

`view.localRefresh` 允许 `spectrum`、`slider` 和 `text` 使用可选的布尔字段
`localRefresh`。先探测 `widget.hasFeature("view.localRefresh")`，旧宿主省略字段。
在桌面异步绘制中，如果只有标记节点的 `values`、`value` 或 `text` 变化，
宿主可以只更新这些节点影响的像素。布局、样式和输入事件仍按完整视图树处理。
组件应把随帧变化的绘制内容通过视图树或 `backgroundLayer` 提供。

`linear` 是默认平滑模式：宿主在大幅缩小不可变图片时先做高质量预滤波，按实际像素尺寸
缓存缩图，计入 DPI、变换和源图裁切；`nearest` 保留原始最近邻采样，适合像素画。
这项质量改进不新增 API 或 feature，旧宿主仍接受相同参数并沿用原有平滑质量。
`referenceIcon` 使用相同的 `alt/fit/alignment/interpolation`，但以当前
组件实例从宿主搜索、文件引用任务或逻辑槽位获得的 1–128 字节 opaque `reference`
代替图片资源句柄；宿主在异步 Shell 图标缓存就绪后重绘，不在渲染热路径同步解码，
也不会把目标路径交给 Lua。该节点本身不授予启动、打开、定位或文件内容权限，对应
feature 为 `view.referenceIcon`。

```lua
view.referenceIcon({
    key = item.id .. ".icon",
    reference = item.reference,
    alt = item.title,
    width = 64,
    height = 64,
})
```

`text`、`badge`、`button`、`link`、`toggle`、`checkbox` 和
`radioGroup` 可通过 `font` 使用
`resource.font()` 返回的包私有字体
句柄，对应 feature 为 `view.font`。这些属性不接受文件路径或跨包句柄。
`icon`/`iconButton` 的 `glyph` 使用宿主 Font Awesome 或 Fluent 字体，`iconButton` 必须
提供 `accessibility.label`。`progressBar`/`progressRing` 接受 0–1 的 `value`、正数
`thickness`、track/fill opacity，并分别使用 style.background/foreground 作为轨道和
进度色。探测 `view.progress.indeterminate` 后，两者还可声明 `indeterminate=true`；此时
`value` 仍须处于 0–1 但不参与绘制，`meter` 不接受该状态。宿主只在对应 desktop/panel
surface 可见时推进动画，不向 Lua 投递逐帧回调；组件隐藏、面板关闭后停止请求帧，预览和
宿主有效动画偏好关闭时使用静态片段。这些节点均由宿主直接绘制，不开放路径、字体文件或
原生绘图对象。

`styledText` 要求 1–64 个非空 `spans`，每个 span 可独立指定
`foreground/fontSize/bold/italic/underline/strikethrough`。宿主把全部 span 合并为一个 DirectWrite layout，统一
执行换行、裁剪、对齐和包私有字体解析，而不是为每段创建布局子节点。基础样式通过
`view.styledText.basic` 探测。

探测 `view.styledText.actions` 后，span 可增加稳定 `key`、`action`、受限 pointer/key
`events`、`contextMenu`、`cursor`、`tooltip`、`accessibility.label` 以及
`hoverForeground/pressedForeground`。生成的独立目标为
`<styledText-key>/<span-key>`；宿主从同一 DirectWrite layout 提取最多 64 个换行片段进行精确
命中，不会把两行之间或行尾之外的包围盒空白当作链接。click、双击、hover、pressed、键盘、
提示和元素级右键菜单都复用普通 action surface 路由，事件的 `targetKey` 是上述生成键。
存在任何交互字段的 span 必须提供 key；重复键、超长生成键或片段超配额会拒绝整棵新树并
保留上一成功树。

探测 `view.styledText.inlineIcons` 后，一个 span 可用恰好一个有效 Unicode scalar 的 `glyph`
替代 `text`，并通过
`iconFont="fa"|"fluent"` 选择宿主内嵌 Font Awesome 或 Fluent 字体。图标与普通文本仍进入
同一个 DirectWrite layout，因此共享换行、基线、对齐、裁剪和精确 span 命中；`fontSize`、颜色、
hover/pressed、action、tooltip 与右键菜单继续有效。图标字体是固定字形，不接受 bold/italic；
带 key 的图标 span 必须提供 `accessibility.label`，避免把私用区字符暴露成无意义名称。
该 feature 不提供包内任意 inline 图片、HTML 或 Markdown。

```lua
view.styledText({
    key = "status",
    spans = {
        { text = "Build ", foreground = 0x94A3B8 },
        { glyph = "\u{f058}", iconFont = "fa",
          foreground = 0x4ADE80 },
        { text = " " },
        { key = "result", text = "passed", foreground = 0x4ADE80,
          hoverForeground = 0x86EFAC, bold = true,
          action = { id = "build.open" },
          events = { contextMenu = { id = "build.menu" } },
          accessibility = { label = "Build result" } },
    },
    accessibility = { label = "Build passed" },
})
```

`monthCalendar` 是受控的六周 Gregorian 日期网格。它要求 `year/month/selectedDate`、
按周日至周六排列的七个本地化 `weekdayLabels`、change `action` 和
`accessibility.label`；`firstDayOfWeek=1..7` 决定显示顺序。`todayDate`、最多 366 个唯一
`eventDates`、`showAdjacentDates` 以及 `selectedStyle/todayStyle/adjacentStyle/eventStyle`
用于有限状态绘制。每个可见日期拥有稳定的 `<calendar-key>/<YYYY-MM-DD>` 命中目标和
独立 hover/pressed/contextMenu；点击投递 `previousSelection/selection`，组件必须写回
自己的 model，宿主不会修改持久状态。

```lua
view.monthCalendar({
    key = "month",
    year = 2026, month = 8, firstDayOfWeek = 2,
    selectedDate = model.selectedDate,
    todayDate = model.todayDate,
    weekdayLabels = { "日", "一", "二", "三", "四", "五", "六" },
    action = { id = "calendar.select" },
    accessibility = { label = "2026 年 8 月" },
})
```

`badge` 要求非空 `text`，默认使用 4 单位 padding 和胶囊圆角，适合紧凑状态标记；
`divider` 通过 `orientation="horizontal"|"vertical"` 表示分隔方向，以 `thickness` 和
`style.foreground` 控制线宽与颜色，垂直分隔线未显式指定尺寸时使用 intrinsic width 并
填满父级高度；`meter` 接受 0–1 `value`，绘制方式与确定进度条相同，但语义是当前读数
而不是任务完成进度，因此必须提供 `accessibility.label`。三者对应
`view.statusVisuals`，不创建原生窗口或逐帧 Lua 回调。

五个数据图形节点只接受 `values` 连续数值数组，每节点 1–512 个有限样本、全树最多
4096 个样本，并要求 `accessibility.label`。`sparkline` 和 `lineChart` 默认按当前数列
自动取值域；`barChart` 自动包含零基线；`waveform` 默认范围为 -1–1，`spectrum` 默认
范围为 0–1。需要固定尺度时必须同时提供有限且满足 `min < max` 的 `min/max`；超出范围
的样本只在绘制时钳制，不修改 Lua 数据。`lineChart` 绘制有界参考线，`waveform` 和跨零
柱图绘制零线；`style.foreground` 和 `fillOpacity` 控制全部图形前景，`thickness` 只用于
`sparkline/lineChart/waveform` 的折线宽度，`trackOpacity` 只用于
`lineChart/barChart/waveform` 的参考线或零线。
节点由宿主在已提交树内直接绘制，不创建逐样本子节点或逐样本事件区域：

```lua
view.waveform({
    key = "waveform",
    values = audio.waveform,
    height = 64,
    style = { foreground = 0x72C7FF },
    trackOpacity = 0.5,
    accessibility = { label = "Output audio waveform" },
})
```

树限制为 512 节点、32 层、单节点 4 KiB 文本、全树 64 KiB 文本和最多 256 个交互
区域；数据图形另有上述逐节点和全树样本额度。未知字段、错误枚举、非连续 children、
重复 key、NaN/Infinity 和越界值会拒绝整次提交。桌面树只布局在底部标题栏之上的内容区。

宿主现在从同一份可枚举节点契约表读取 44 个已公开节点的名称、所属 feature、默认
accessibility role、允许属性、直接必需属性和子节点策略。Lua 解析器会在布局前按该表拒绝拼错字段或
用在错误节点上的字段；例如 `columns` 不能用于 `row`，`source` 不能用于
`referenceIcon`，叶节点也不接受 `children`。子节点策略固定为：

| 策略 | 节点 | 约束 |
|---|---|---|
| 任意组合 | `box/row/column/grid/flow/stack` | 0 个或多个普通节点，仍受全树深度和数量额度限制 |
| 单一内容 | `scroll/listItem/slotItem` | 必须恰好一个可见内容节点 |
| 集合窗口 | `list/gridList/virtualList/virtualGrid` | 正常态只接受直接 `listItem`；empty/loading 替代态恰好一个可见节点 |
| 宿主槽位 | `slotSurface` | binding 最多一个 `slotItem`，collection 只接受 `slotItem`；空态可有一个非槽位节点 |
| 叶节点 | 文本、图片、控件、状态、图表、日历和 `spacer` | 不接受 `children` |

属性矩阵同样拒绝“接收后无效果”的通用字段：字体、排版和文本流字段只允许用于文本/标签、
输入/选择、图标和月历等实际消费它们的节点；`gap` 只用于线性、网格、flow、虚拟集合和
radioGroup；`alignItems/justifyContent` 只用于会执行对应对齐算法的布局；`clip/overflow` 只用于
拥有后代的容器。需要给图片裁圆角或背景时应使用 `style`，不要把后代裁剪属性放在叶节点上。
其中输入和 select 只消费 `fontSize/textAlign/locale/textDirection`，radioGroup 与月历额外消费
`bold`，其余高级字重、字形、行高、字距和文本流字段只开放给真正使用 DirectWrite 通用文本
管线的文本、标签和图标节点。divider 只使用 `thickness`，不接受进度/图表的
`trackOpacity/fillOpacity`；select 的选中项当前使用宿主固定状态色，也不接受仅供
toggle/checkbox/radioGroup 使用的 `checkedStyle`。图表属性也按实际绘制路径区分：柱图和频谱
不接受未消费的 `thickness`，sparkline 和频谱不接受未消费的 `trackOpacity`。
全部 146 个属性还具有可枚举的语义值类型；跨节点一致的标量范围（例如 opacity 0–1、
fontSize 1–512、grid span 1–64）由同一契约登记。节点相关的组合约束仍会在场景校验阶段执行，
例如 slider/numberInput 必须满足 `min < max`、`value` 位于范围内且 `step` 不大于跨度。
Lua 解析器会在构造节点前按该契约拒绝通用标量越界值，不会把它们延迟为布局时空白。
基础 string/enum/boolean/number/integer 类型同样严格按目录检查；数字不会隐式成为文本，
数字字符串也不会隐式成为 number。`value` 是明确登记的 string-or-number 联合类型，随后再由
text input 或数值控件的节点契约收窄。
enum 属性的允许值也可从同一契约枚举并由 Lua 入口统一校验，包括节点 type、布局方向、图片
fit/interpolation、文本流、可见性、校验状态和集合选择模式；拼错值会拒绝本次 tree commit。
length、edge-insets、resource、color、array/node、style、transition、tooltip、accessibility、events
和 action 等结构值先按目录检查 Lua 外形，再由对应解析器校验内部字段与额度。
每项属性同时登记可能影响的 layout、paint、hit-test、input、accessibility、resource 和 tree
宿主域；这套信息用于工具审计及后续增量失效，不改变组件声明式提交模型。
工具还可逐节点查询属性默认：`required`、不适用、固定 Lua 表达式和条件默认是不同状态。
例如 badge padding 为 4、输入 padding 为 8、radioGroup gap 为 8、scroll/list 默认为纵向；
divider 尺寸和数据图自动范围保留为条件默认，不会生成错误的固定值提示。

该表也登记 17 个公开事件的负载类别和逐节点适用性，以及 UIA ControlType、基础 Pattern 和宿主键盘可聚焦性，宿主能从
布局结果生成语义快照，并已通过 Windows UIA Fragment Provider 暴露组件/元素树、基础属性、
边界、父子/兄弟导航、点命中与宿主焦点。Invoke、Toggle、RangeValue、Value、
ExpandCollapse、SelectionItem 和 Scroll Pattern 已连接到同一套 Lua action/受控输入或宿主滚动
通道，Selection 容器、Grid 与 GridItem 也会输出当前受控状态和零基行列坐标。事件中的
`source` 为 `accessibility` 且 `trustedGesture=false`，不会借辅助技术操作扩大权限。UIA
Provider 会在成功桌面帧后按稳定语义 ID 差分并发送结构、焦点、边界、名称、启用、离屏、开关、
选择、RangeValue、Value、展开和滚动状态变化，不会每帧广播未变化属性。其中 `radioGroup` 的选项、展开 `select` 的选项和
`monthCalendar` 的日期已经作为稳定的 SelectionItem 子元素输出，父控件提供 Selection Pattern，
可由辅助技术单独聚焦和选择；受控集合的单选/多选、添加和移除选择也复用
`previousSelectedKeys/selectedKeys` 建议。滚动容器提供 Scroll，网格及当前已实体化的单元提供
Grid/GridItem；任意未实体化集合项仍未形成完整 UIA VirtualizedItem/ScrollItem 协议，真实 Narrator
验收也尚未完成；默认值/范围、视觉状态、动画额度和错误码也未全部迁入，
作者仍应以本节各 feature 的细化说明为准。

探测 `view.accessibility.metadata` 后，声明式节点的 `accessibility` 表除 `role/label` 外还支持：

- `value` 覆盖面向辅助技术的值文本，不修改组件受控值；`hint` 进入 UIA HelpText；
- `labelledBy/describedBy` 引用同一棵树中另一个稳定节点 key。前者提供 Name 与 LabeledBy，
  后者追加 HelpText 并提供 DescribedBy；未知、自引用或没有可读文本的目标会拒绝整棵树；
- `headingLevel=1..9`、`live="off|polite|assertive"`、一基的
  `positionInSet/setSize`；live 节点的名称、值或帮助变化会发送 LiveRegionChanged；
- `rowIndex/columnIndex` 必须成对用于 grid/gridList/virtualGrid 的直接子节点，公共值从 1 开始，
  UIA GridItem 输出转换为从 0 开始；
- `hidden=true` 从语义树移除整棵子树但保留视觉布局。宿主拒绝用它隐藏可聚焦、带动作或带
  交互控件的子树，避免产生只能用鼠标操作的目标。

语义字符串受单节点 4 KiB 与全树 64 KiB 文本额度约束。`role` 同时输出 UIA AriaRole，
`value/hint/heading/live/positionInSet/setSize` 分别映射到 ItemStatus、HelpText、HeadingLevel、
LiveSetting、PositionInSet 和 SizeOfSet；关系目标仍在语义树中时还会输出原生 UIA provider 关系。

即时模式的 `interaction.region` 也进入同一种宿主语义快照，因此使用 `render()` 的组件应为
每个有意义的元素填写稳定 `key`、`accessibility.role` 与 `accessibility.label`；纯命中区域若不
声明语义不会出现在无障碍树中。探测 `interaction.accessibility.metadata` 后还可声明
`value/hint/headingLevel/live/positionInSet/setSize/hidden`；即时 region 是扁平语义集合，不接受
跨 region 的 labelledBy/describedBy 或 grid 行列关系。快照只收集当前可见、有效且非预览的 v2 实例。

探测 `view.surface.panel` 后，`panel(context, model)` 可返回同一份受限声明式树。宿主为 panel
单独维护上一成功树、交互区域、滚动偏移、输入控件与焦点，桌面重渲染不会清空这些状态；
指针、滚轮、元素级菜单、键盘与 action/change 事件均路由到 panel，并在上下文或事件中标识
`surface="panel"`。panel 返回 `nil` 时仍可使用即时绘制与即时控件。panel 的声明式语义树尚未
导出到当前桌面 UIA Fragment Provider，`view.logicalSlots` 的原生重排/移除也仍以桌面 surface
为边界；作者不得据此宣称 panel 已有完整辅助技术或宿主槽位支持。

探测 `view.surface.dialog` 后，`dialog(context, model)` 使用同一份辅助 surface 场景管线，
但宿主将其居中并加非阻塞模态遮罩。dialog 活动时，遮罩外的左/右/中键、滚轮、移动与双击
不会穿透桌面；焦点和键盘事件留在 dialog，关闭按钮始终可用。`dismissOnOutside` 默认 false，
`dismissOnEscape` 默认 true。一个实例同时只拥有一个 panel 或 dialog；打开新辅助 surface 会
关闭旧 surface。dialog 同样尚未导出到桌面 UIA Fragment Provider。

panel、dialog 或 popover 打开后，宿主在其首棵成功场景中自动聚焦 Tab 顺序里的第一个
可聚焦元素，使方向键、Enter 和空格立即作用于辅助界面；同一打开回调中通过
`control.focus()` 提交的显式目标优先。该自动聚焦每次打开只执行一次，后续重绘不会在用户按
Escape 清除焦点后再次抢回；首帧尚无可聚焦元素时会等到首次成功提交此类元素。
打开回调中的聚焦许可仅用于 `control.focus()`，其他操作仍执行各自的手势和权限检查。
较早构建可能错误地以 `trustedGestureRequired` 拒绝此类聚焦请求，需要更新宿主；接口与 API 版本不变。

探测 `view.surface.popover` 后，`popover(context, model)` 复用辅助 surface 场景管线，但位置
来自 `widget.openPopover({ anchorKey=... })` 指向的当前成功 desktop scene 元素，而不是鼠标
坐标或 Lua 提供的任意屏幕坐标。宿主将元素局部命中范围转换为桌面范围，应用 placement、翻转
与工作区钳制；滚动出裁剪区、禁用、未知或陈旧 key 会使打开返回 false。popover 默认非模态、
外部点击与 Escape 均关闭，与 panel/dialog 互斥；嵌套辅助 surface 打开被拒绝。popover 语义树
同样尚未导出到桌面 UIA Fragment Provider。

`view.tree.core` 仍不是完整 `view.tree`：业务状态失效时仍提交完整树；只有
`view.transition.visual/view.transition.transform` 的插值帧会复用上一棵成功树。当前尚无可变高度虚拟集合、
完整 UIA 虚拟集合/ScrollItem Pattern 或差量资源复用。
需要这些能力的组件应继续使用已经公开的细粒度 feature 或等待对应能力；不得把
`view.tree.core` 当作稳定完整控件集声明。

### `slots.model` 与 `view.logicalSlots`

API v2 包可在 `widget.json` 中静态声明单项绑定或有界集合。当前只支持
`operation="reference"`，引用原对象而不移动、复制或删除它：

```json
"slots": {
  "primaryApp": {
    "kind": "binding",
    "accepts": ["app.reference"],
    "operation": "reference",
    "replacePolicy": "allow",
    "allowClear": true
  },
  "favorites": {
    "kind": "collection",
    "accepts": ["desktop.item", "app.reference", "filesystem.reference"],
    "operation": "reference",
    "capacity": 32
  }
}
```

一个 collection 可选设定 `desktopDropTarget: true`（feature `slots.desktopDropTarget`），将桌面组件的可见矩形作为追加引用的原生投放区，适用于即时绘制或自定义布局。每包只允许一个整面投放区。这个槽位使用整面投放几何，条目点击和旋转等手势仍由组件处理。

桌面渲染包可在清单根声明 `"extends": "collection"` 并将 `collection.renderer` 加入 `requiredFeatures`。宿主创建空的渲染组件并显示拖入集合的提示。用户拖入已有集合作为内容来源。集合保留原 ID、名称、成员、顺序、快捷导航分类、Dock 引用和集合组能力；Lua 仅绘制绑定后的桌面表面。宿主菜单可释放集合，删除渲染组件也会释放集合。可信用户动作中调用 `widget.openCollection()` 可打开原生集合弹窗，返回是否接收及可选的错误原因。

清单可在 `optionalFeatures` 或 `requiredFeatures` 中声明 `collection.renderer.storageSources`，允许桌面文件、映射文件夹、文件组和集合组也作为来源。桌面视图读取原生容器当前分类、活动标签或搜索结果中的有序文件。打开的是原组件的完整弹窗，文件复制或移动、拖出、排序及标签切换沿用该来源的规则。手动释放或删除渲染组件会恢复原生外观。使用可选声明时，早期 1.0.19.0 构建仍可绑定普通集合。

声明并探测可选特性 `collection.renderer.groupSources` 后，可用 `widget.collectionSources()` 枚举当前绑定文件组或集合组的可见子项。数组按原生顺序返回，各项含 `reference`、`title` 和 `active`。普通来源、无绑定和预览返回空数组。读取需 `desktop.read`。从可信用户动作调用 `widget.selectCollectionSource(reference)`，需 `desktop.read` 和 `desktop.action`，返回宿主是否接收切换请求。引用只对当前绑定组中仍可见的子项有效。宿主在交互结束后更新原生组，球面与已展开弹窗从同一活动子项读取内容。较早的宿主构建继续使用原生弹窗的切换入口。

渲染包声明 `collection.renderer.menuVisibility` 后，可通过清单根字段 `hiddenCollectionMenuItems` 隐藏绑定对象桌面右键菜单中的原生显示项。值为互不重复的字符串数组，省略或空数组保留全部菜单。支持 `displayMode`（大文件夹／滚动容器）、`singleCellDisplay`（一格图标／组件）、`contentView`（列表／网格）、`listColumns`、`listDetails`、`largeFolderTitleless`、`expandOnHover`（标题栏展开）、`demoIconCategory` 和 `fileFilters`（分类、搜索框、日期分组的显示开关）。设置仅影响桌面菜单，展开后的弹窗及原生配置继续可用。此能力可选声明以兼容旧宿主，旧构建显示原菜单。

渲染包可选声明 `collection.renderer.itemMenu`。用户在绑定的桌面内容上右键时，`menu(ctx, model, request)` 的 `request.x/y` 与指针动作使用相同的局部坐标。用与单击一致的命中规则选中并高亮成员，返回 `ui.menu({collectionItem=成员.reference})`，即可交给宿主显示该成员的原生右键菜单。宿主复核当前实例成员与原生数据源。空白处可照常返回组件菜单。Dock、弹窗背景、菜单刷新和旧宿主省略这两个坐标。

渲染包同时声明 `collection.renderer.itemMenuAnchor` 后，可在上面的菜单结果中增加 `collectionItemAnchor = {left, top, right, bottom}`。四个数使用同一桌面组件局部坐标。宿主裁剪矩形并核对菜单的命中点，用它定位该成员的重命名编辑框。省略或提交无效矩形时，宿主使用右键触发位置。旧宿主继续使用原有成员菜单。

集合渲染包可在 `optionalFeatures` 声明 `collection.renderer.nativeDuringDrag`。宿主开始桌面内部拖放或接收外部拖放时，桌面上的绑定实例立即按源组件的原生布局显示，落点和插入反馈使用原生规则。拖放结束后恢复自定义渲染。组件内的指针手势仍由组件处理。未声明此能力的渲染包以及旧宿主沿用拖到自定义表面上停留后展开原生弹窗的方式。Dock 和原生入口继续遵循各自的展开规则。

集合渲染包可在 `optionalFeatures` 声明 `collection.renderer.openOnMiddleClick`。桌面上的绑定实例收到无 Ctrl 或 Shift 修饰的中键点按时，宿主在释放后打开源集合弹窗。中键拖动沿用组件移动规则。旧宿主仍支持中键拖动，可同时保留 `widget.openCollection()` 的其他触发入口。

集合渲染包可在 `optionalFeatures` 声明 `collection.renderer.autoCreateOnDrop`。未绑定的桌面渲染器同时提示拖入现有收纳组件或直接拖入项目。首次成功收纳时，宿主在渲染器的位置建立并绑定清单 `autoCreateOnDrop` 指定的原生结构。取消拖放、源读取失败或文件操作未产出项目时，渲染器保持待绑定状态。旧宿主仍可手动绑定。

`autoCreateOnDrop.type` 支持 `collection`、`collection-group`、`file-categories`、`folder-mapping` 和 `file-group`。省略整个字段时创建普通集合。其他类型同时声明 `collection.renderer.storageSources`。集合组的 `children` 由 `collection` 组成，文件组接受 `file-categories` 和 `folder-mapping`。每份组配置支持一至八个子组件，`dropChild` 从 1 开始，指定首批项目进入的子组件和初始活动标签。组省略 `children` 时创建一个默认子组件，省略 `dropChild` 时使用第一项。创建文件夹映射时由宿主请求用户选择目录，随后按原生映射的文件拖放规则执行。

```json
{
  "extends": "collection",
  "optionalFeatures": ["collection.renderer.autoCreateOnDrop", "collection.renderer.storageSources"],
  "autoCreateOnDrop": {
    "type": "collection-group",
    "children": ["collection", "collection"],
    "dropChild": 2
  }
}
```

在 render 中使用 `local revision, items = widget.collectionItems(previousRevision)` 读取当前实例的有序成员，需 `desktop.read` 权限。首次省略修订号；修订相同时仅返回修订号。绑定来源变更会更新修订号，即使成员保持相同。每项含 `id/reference/title/kind/source/type/availability`。引用可用于 `draw.icon` 和已授权的 `shell.openItem` 任务。当前宿主打开这类成员时沿用原生打开及文件夹预览设置，预览面板由宿主显示。组件预览使用空集合，普通 Lua 实例没有原生集合时返回 nil。原生集合遵循宿主的成员容量与多选规则。

探测 `slots.collectionPopup` 后，可信用户动作中可调用 `slots.collection(id):open()`。返回 true 表示已请求打开，拒绝返回 false 和错误原因。宿主弹窗提供添加、单击打开、拖动改变顺序及右键条目操作。按住成员拖出弹窗可向 Windows Shell 目标提供复制或链接，应用引用仅提供链接。取消拖出或成功放置均保留原槽位成员。启动遵守原应用或桌面操作权限，目标决定接纳的拖放效果。预览不打开弹窗。

每包最多声明 16 个槽位，集合容量为 1–64。`slots.binding(id)` 与
`slots.collection(id)` 只接受 manifest 中同 kind 的 ID。读取方法 `id/revision/state/
capacity/item/items` 可在 view 中调用；`bind/add/clear/remove/move` 会持久化宿主管理模型，
只能由当前可信用户 action 调用，预览和普通 render/data/timer 回调会以
`userGestureRequired` 或 `previewReadOnly` 拒绝。`bind/add` 接受 `app.search`、
`desktop.search`、`everything.search` 或文件引用任务返回的当前实例 opaque ref，成功后
返回 `SnowLogicalSlotChange`；槽位会发出新的持久 opaque `item.reference`，可继续交给
`view.referenceIcon` 显示宿主图标，或交给对应的 `app.launch`、
`shell.openItem/revealItem` 任务执行受权限和可信手势约束的操作。
当宿主应用目录核对改变持久应用引用的可用性时，revision 同样递增并发送 operation 为
`availability`、source 为 `host.catalog` 的 `slot.changed`；这类宿主状态更新不进入用户撤销历史。
文件系统引用的路径或文件/文件夹类型发生变化时使用同一 operation，source 为
`host.filesystem`。

声明式树必须准确反映同一宿主快照。binding 的 surface 可有一个 placeholder 或一个
`slotItem`；有绑定时必须提交该 item。collection 的直接 children 必须按宿主顺序完整提交
为 `slotItem`。伪造、漏掉、重复或交换 reference，以及可选 `revision` 不匹配，都会拒绝
整棵新树并保留上一棵成功树：

```lua
local favorites = slots.collection("favorites")
local children = {}
for _, item in ipairs(favorites:items()) do
    children[#children + 1] = view.slotItem({
        key = item.id,
        reference = item.reference,
        accessibility = { label = item.title },
        child = view.text({ key = item.id .. ".title", text = item.title }),
    })
end

return view.slotSurface({
    key = "favorites",
    collection = "favorites",
    revision = favorites:revision(),
    dropStyle = {
        background = "surfaceVariant",
        borderColor = "borderStrong",
        foreground = "systemAccent",
        borderWidth = 2,
        cornerRadius = 10,
        opacity = 0.8,
    },
    emptyContent = view.text({
        key = "favorites.empty",
        text = "Drop a favorite here",
        textAlign = "center",
    }),
    children = children,
})
```

探测 `view.logicalSlots.emptyContent` 后，binding 和 collection 的 `slotSurface` 都可携带一个
可见 `emptyContent` 节点。宿主快照为空且本次没有 `slotItem` children 时，该节点成为唯一直接
child 并填满 surface；快照非空时它不会替换真实条目，Lua 漏报条目或伪造空态仍会拒绝整棵新树。
旧 binding 用单个 `child` 表示空态的写法继续兼容，但新组件应使用 `emptyContent`，以便与已绑定
条目的 `child` 明确分离。`loadingContent` 仍只属于普通/虚拟集合，逻辑槽位没有 Lua 自定的加载态。

探测 `view.logicalSlots.dropStyle` 后，`slotSurface` 可声明 `dropStyle`。只有宿主已经按
manifest `accepts`、容量和替换策略确认当前对象可以放置时才显示该样式；它不能放宽接收规则，
也不能改变命中范围。`background`、`borderColor`、`borderWidth`、`cornerRadius` 和 `opacity`
作用于整个经过裁剪的合法 surface，`foreground` 只设置宿主插入线或空槽轮廓颜色。语义颜色
token 会按组件主题和系统高对比度解析；省略某个颜色时保留对应的宿主默认反馈。桌面/Explorer
原生拖入、`slots.pointerReorder` 的同槽重排和 `slots.pointerTransfer` 的跨槽转移使用同一目标样式，但插入位置、线宽和拖放对象仍
完全由宿主管理，Lua 不会收到逐帧坐标或原生对象。

探测 `slots.pointerReorder` 后，collection 中有至少两个项目时，用户可从任一已提交
`slotItem` 内直接按住拖动。未越过系统拖动阈值时仍按普通声明式 click 处理；越过后由宿主
接管捕获，实时绘制源项目轮廓和插入线，释放时按 item ID 原子调用同槽 move，并写入同一
undo/redo 历史。成功变化通过 `slot.changed` 以 `source="host.pointer"` 投递；Lua 不接收
高频拖动坐标，也不能伪造插入位置。binding 和槽位外拖出不属于该 feature。

探测 `slots.pointerTransfer` 后，即使来源 collection 只有一个项目，也可继续拖到同一组件内
另一个已提交、类型兼容且未满的 collection。目标已有同一 kind/target 时拒绝重复；释放后
宿主保留原 opaque item ID/reference，同时更新两个 revision，并把转移记为一个历史事务。

探测 `slots.keyboardNavigation` 后，选中单个 Lua 组件时按 `Tab` / `Shift+Tab` 可进入并循环
当前已提交且可见的 `slotItem`，方向键按屏幕空间位置移动宿主焦点，`Escape` 退出。若焦点项
自己声明了 `events.click`，`Enter` 或空格会以可信 `source="keyboard"` action 激活它；宿主
不会猜测或代替触发其任意子控件。collection 焦点项可用 `Alt+方向键` 在同槽内原子移动，
`Delete` 可移除 collection 项或 `allowClear=true` 的 binding，二者都进入同一 undo/redo
历史，并以 `slot.changed source="host.keyboard"` 通知 Lua。宿主直接绘制焦点轮廓，不向 Lua
投递高频按键；普通声明式控件使用 `view.keyboardNavigation.basic`，UI Automation 仍未完成。

提交成功的 `slotSurface` 现在也是宿主原生拖放面。桌面项目、应用快捷方式或 Explorer
文件拖到该区域时，宿主先按 manifest 的 `accepts`、binding 替换策略及 collection 容量
进行命中判断，再显示插入预览并原子保存引用；不会移动、复制或删除真实对象。当前原生
入口一次只接收一个对象，多选拖入会在命中前拒绝。组件或组件分组标签不会进入逻辑槽位。

探测 `slots.hostPicker` 后，可在当前可信 action 中调用 binding 或 collection 句柄的
`pick()`。宿主会打开复用快速导航索引的选择界面，只显示 manifest `accepts` 允许的应用、
桌面项目或文件候选；选择结果直接成为持久化 opaque reference，collection 默认追加一项。
选择器不会授予文件内容权限，取消也不会产生事务；collection 满容量时不会打开。

宿主拖放、选择器或槽位项菜单提交后会派发 `event.kind == "slot.changed"`，字段为 `slotId`、
`slotKind`、`revision`、`operation`、opaque `itemIds`，以及 `source == "host.drop"`、
`"host.picker"`、`"host.menu"`、`"host.pointer"` 或 `"host.keyboard"`。Lua 应重新读取对应句柄并重算 view，不能把事件内容
当作可写模型。可分别探测 `slots.nativeDrop`、`slots.nativeContextMenu`、
`slots.pointerReorder`、`slots.keyboardNavigation` 与 `slots.event.changed`。原生槽位项菜单只显示该项的向前/向后移动和移除操作，不会附加
组件总菜单；binding 是否能移除遵守 manifest 的 `allowClear`。同一组件内从一个 collection
拖到另一个兼容 collection 时，`operation="transferred"`，主 `slotId/revision` 表示目标，
`relatedSlotId/relatedRevision` 表示来源；opaque item ID/reference 保持不变，两个槽位作为
一个事务持久化和撤销。目标类型不接受、已有同一引用或容量已满时不提交。原生槽位项拖出及
跨组件/跨实例转移仍未接入。

探测 `slots.history` 后，可在当前可信用户 action 中调用 `slots.undo()` / `slots.redo()`；
它们按组件实例维护最近 32 次宿主槽位事务，返回 operation 为 `undone` / `redone` 的
`SnowLogicalSlotChange`。`slots.canUndo()` / `slots.canRedo()` 可在 view 中读取。新事务会清空
redo 栈，热重载或重启不会恢复历史。探测 `slots.hostHistory` 后，选中单个 Lua 组件时
宿主还会将 Ctrl+Z、Ctrl+Shift+Z 和 Ctrl+Y 路由到同一历史；没有可用槽位历史时不会
吞掉原桌面快捷键。键盘槽位操作与 Lua 主动调用的历史操作共享相同的最近 32 次边界。

### `interaction` 与元素级菜单

即时绘制没有宿主可识别的元素。`interaction.region(spec)` 在 `render` 内为当前
桌面 surface 提交语义命中区域；一次成功 render 会原子替换上一成功帧的完整集合，
render 抛错时继续使用上一集合。首版最多 256 个 region，稳定 `key` 为 1 到 128
个 UTF-8 字节，后提交的重叠区域位于上层。

```lua
local function render(context, model)
    local key = "primary-action"
    local hovered = interaction.isHovered(key)
    local pressed = interaction.isPressed(key)
    draw.rect(12, 12, 120, 36,
        pressed and 0x315F8F or (hovered and 0x477FB5 or 0x365F86), 8)
    draw.text(28, 20, "Open", 15, 0xFFFFFF)
    interaction.region({
        key = key,
        shape = { type = "roundedRect", x = 12, y = 12,
            width = 120, height = 36, radius = 8 },
        cursor = "hand",
        events = {
            click = { id = "item.open", value = { itemId = "primary" } },
            contextMenu = { id = "item.menu",
                value = { itemId = "primary" } },
        },
        accessibility = { role = "button", label = "Open" },
    })
end
```

shape 首版支持 `rect`、`roundedRect` 和 `circle`；cursor 支持 `default`、`hand`、
`text`、`crosshair`。events 支持 `pointerEnter`、`pointerLeave`、`pointerDown`、
`pointerUp`、`pointerMove`、`click`、`doubleClick`、`wheel` 和 `contextMenu`。
桌面即时区域还可按“独立悬浮层”的约定绑定 `dragStart`。
动作 `value` 会被深拷贝，只允许 nil、布尔、有限数字、字符串、连续数组和字符串键
对象，限制 8 层、256 个节点和合计 16 KiB 字符串。普通 hover/click 不需要权限。

在清单声明 `interaction.pointerHoverMove` 后，桌面命中区域即使没有按下鼠标也会收到绑定的
`pointerMove`。事件给出与点击相同的局部坐标，不授予可信手势。按住指针时沿用原有捕获路径，
宿主不会为无变化的悬停移动安排额外重绘。

探测 `interaction.pointerCapture` 后，即时 region 也可声明 `capturePointer=true`，并同时绑定
`pointerMove` 或 `pointerUp`。其主指针捕获、终止条件和不合成越界 click 的规则与声明式节点一致。

探测 `interaction.tooltip` 后，region 可声明最多 4096 UTF-8 字节的字符串 `tooltip`；探测
`interaction.tooltip.rich` 后也可使用与声明式节点相同的 `{title?, text}`。两者都由宿主在命中区域内
触发显示。气泡锚定区域可见边界，优先在下方居中，底部空间不足时尝试翻到上方。独立桌面组件的气泡
可以伸出组件边界，在指针所在显示器的屏幕范围内定位。集合渲染器、内联预览和辅助面板的气泡以其
各自表面为边界。同一区域内的鼠标位置不改变气泡锚点。声明式节点的 tooltip 使用相同定位规则。
探测 `interaction.tooltip.anchor` 后，即时 region 可为桌面原生提示另设 `tooltipAnchor={x,y,width,height}`。
该矩形使用组件局部坐标，宽高须为有限正数，并且必须同时提供非空 `tooltip`。它仅改变气泡位置，
命中、点击和指针捕获仍使用 `shape`。独立桌面组件使用显式锚点时，竖向组件优先在侧面显示，
宿主为内容留出空间。无效锚点与旧宿主沿用区域默认位置。
探测 `interaction.keyboard` 后，region 可声明
`focusable`、`tabIndex=-1..32767` 及 `events.keyDown/keyUp`。默认仍从受控类型、click 或文本输入
role 推导焦点；显式 `focusable=false` 会退出焦点，key 观察目标必须可聚焦。按键事件与声明式
版本使用相同负载和按下/释放配对，`interaction.isFocused(key)` 可用于绘制焦点状态；这些事件
不能取消宿主激活、组件槽位快捷键或字符/IME 输入。

`interaction.dragImage` 允许即时绘制区域声明 `dragImage = imageHandle`。接受当前实例仍有效的
运行时 `SnowImageResource`，例如剪贴板读取或订阅返回的句柄。用户在区域内按下左键并越过
系统拖拽阈值后，宿主将该图片作为 OLE 复制数据提供给目标程序，支持 DIBV5 位图和虚拟
`Image.png` 文件。开始拖拽会消费本次点击。宿主在启动时检查区域和图片句柄，预览和脚本
事件无法发起系统拖拽。Lua 不接收拖拽目标、文件路径或拖拽结果。

即时绘制滚动区域使用 `interaction.scroll(spec)`，不要调用 v1
`ui.scrollArea`：

```lua
local scroll = interaction.scroll({
    key = "items",
    shape = { type = "rect", x = 0, y = 0,
        width = layout.width(), height = layout.height() },
    contentHeight = 1200,
})
draw.pushClip(0, 0, layout.width(), layout.height())
-- 使用 scroll.offset 把内容坐标换算为视口坐标后绘制。
draw.popClip()
```

scroll key 同样是实例内稳定的 1–128 字节 UTF-8 字符串；只接受正尺寸 rect。默认纵向并要求
`contentHeight`；探测 `interaction.scroll.orientation` 后可声明 `orientation="horizontal"` 并改用
`contentWidth`，两个 content 字段互斥且上限均为 1,000,000 逻辑单位。返回值始终包含主轴
`offset/maximum/orientation/viewportExtent/contentExtent`，并按轴额外返回
`viewportHeight/contentHeight` 或 `viewportWidth/contentWidth`。宿主处理滚轮和触控板 wheel
增量、钳制偏移、重绘及对应方向滚动条；组件必须用成对的 `draw.pushClip/popClip` 裁剪内容。
`interaction.setScrollOffset(key, offset)` 只在当前 render 已注册同 key 区域后设置并
返回实际偏移。滚动不需要 `ui.input` 权限，基础 feature 为 `interaction.scroll`，横向扩展为
`interaction.scroll.orientation`。

支持 `draw.clip.edgeFade` 时，可为上面的 `draw.pushClip` 传入第五个参数
`{ scroll = scroll, fadeLength = ui.metrics().layoutRowHeight * 0.5 }`。传入已经更新偏移的
`interaction.scroll` 返回值。宿主按滚动方向对可见区域内的即时绘制内容应用透明度遮罩，
渐隐长度受端外剩余内容和四分之一可视区限制。无溢出时内容保持完整可见。
宿主滚动条和其它独立绘制的叠层沿用自身样式。背景绘制回调使用普通裁剪。

声明式 `view.scroll`、`view.virtualList` 和 `view.virtualGrid` 可在探测
`view.scroll.edgeFade` 后通过 `edgeFade` 指定渐隐长度。两类距离都以当前绘制坐标为单位，
范围为 0–4096，默认 0。渐隐只作用于内容的绘制，滚动范围和交互命中由原有布局决定。

右键命中带 `contextMenu` 绑定的 region 后，宿主同步调用 descriptor 的 `menu`：

```lua
local menuOpenImage = resource.image("menuOpen")
local pinGlyph = utf8.char(0xF601)

local function menu(_context, _model, request)
    if request.id ~= "item.menu" then return nil end
    local pinTitle = l10n.tr("menu.pin")
    local pinStatus = storage.get("pinned") and l10n.tr("menu.on") or l10n.tr("menu.off")
    return ui.menu({
        { id = "item.open", label = "Open", image = menuOpenImage },
        { id = "item.pin", label = pinTitle .. "\t" .. pinStatus,
            icon = pinGlyph, iconFont = "fluent",
            keepOpen = widget.hasFeature("interaction.contextMenu.keepOpen") },
        { label = "Open with", children = {
            { id = "item.open.editor", label = "Editor" },
            { id = "item.open.browser", label = "Browser" },
        } },
        { type = "separator" },
        { id = "item.remove", label = "Remove" },
    })
end
```

基础菜单项支持唯一字符串 `id`、`label`、`enabled`、`checked`、separator 和宿主
字体 glyph。探测 `interaction.contextMenu.submenu` 后，无 `id` 的普通项可通过 `children`
形成子菜单；动作 `id` 在整棵树中唯一，最多嵌套 3 层，整棵树（含父项和分隔线）最多 64 项。
探测 `interaction.contextMenu.resourceImage` 后，普通项或子菜单父项可用 `image=resource.image(...)`
显示已声明的包内图片；它与宿主字形 `icon` 互斥，不接受媒体封面、剪贴板图片等临时运行时句柄。
普通菜单项的 `label` 可用 `标题 .. "\t" .. 状态` 在右侧对齐显示本地化状态。
仅由无图标选项组成的子菜单可使用 `checked`。带图标的父入口属于上一级菜单。
宿主从已解码的包资源缓存生成按菜单 DPI 限制尺寸的预乘 alpha 位图，菜单关闭后释放副本；禁用项
降低整体图像不透明度。图片解码失败时 `resource.image(...)` 已在组件入口加载阶段报错，不在打开
菜单时同步读取文件。
回调必须同步、快速且不执行 I/O。用户选择叶子项后收到
`event.kind == "action"`，其中 `id` 为菜单项 ID，`source == "contextMenu"`，并带
原 region 的 `targetKey` 与 `value`。动作投递时会核对原组件运行实例和目标。
`request.scope` 为 `element` 或
`component`。浮层内两者只显示作者项目。其他入口的元素级菜单独立显示，组件级菜单才与 SnowDesktop 的设置、授权、诊断和
移除入口合并。该 API 不要求 `ui.contextMenu` 权限；对应 feature 为
`interaction.region`、`interaction.pointerActions` 和 `interaction.contextMenu`；嵌套菜单另需
`interaction.contextMenu.submenu`，包内图片另需 `interaction.contextMenu.resourceImage`。

作者可在普通菜单项、子菜单父项或分隔线上设置 `visibleOn`，例如
`{ id = "item.pin", label = pinTitle, visibleOn = { "statusBar", "dock" } }`。
列表可包含 `desktop`、`statusBar`、`dock`、`panel`、`dialog`、`popover` 和 `floating`，每个名称最多出现一次。
省略时在所有原有位置显示，空列表在所有位置隐藏。父项隐藏时其整组隐藏，宿主也会省略过滤后无选项的子菜单。
该字段只作用于作者在 `ui.menu` 返回的项目。旧宿主忽略它，需要兼容时可用
`widget.hasFeature("widget.menuItemVisibility")` 探测，或按回调的 `request.surface` 构造项目列表。

探测 `interaction.contextMenu.keepOpen` 后，叶子项可设 `keepOpen = true`。
宿主先同步投递这次动作，再用同一目标调用 `menu`，刷新文字、图标、启用和勾选状态。
菜单项的 ID、顺序、分隔线和嵌套结构须保持稳定，已展开的子菜单可继续操作。
原实例或绑定失效、回调失败、返回空菜单或结构变化时，本次菜单关闭。
普通动作及旧宿主沿用点击后关闭的行为。用于打开设置、选择器等界面的操作保持默认行为。

探测 `ui.semanticMetrics.rowUnit` 后，`ui.metrics()` 仅返回
`layoutRowHeight`。它表示搜索框、普通输入、按钮或单行条目的可见内容高度，不包含组件
外边距和行间距。宿主在“外观 > 界面与布局”中以页面 `cu` 保存 Lua 组件行高；运行时
结合页面 CU、纵向跨度和 Windows 文本缩放解析该值。一至两行组件使用页面基准，更高
组件的行高缓慢增长；同一纵向跨度的组件获得相同行高，横向跨度不会改变它。
`panel`、`dialog` 和 `popover` 回调使用页面基础行高，不叠加桌面组件的纵向跨度增长；
页面行高设置和 Windows 文本缩放仍然生效。弹窗的字号及控件尺寸因此不随来源组件的跨度变化。
宿主会在包入口和 `setup()` 执行前应用当前初始跨度；后续调整大小仍会改变该值，因此组件应在
每次 `view` 或 `render` 中读取，不要在 `setup()` 中缓存。

组件以 `layoutRowHeight / 28` 作为自己的统一比例，自行派生字体、间距、图标、圆角和
描边。例如普通正文可用 `row * 12 / 28`，辅助文字可用 `row * 10 / 28`。搜索框、普通
输入、导航按钮和单行条目使用 `1x layoutRowHeight`，外边距和行间距由组件另行添加；
多行列表项使用行高的明确倍数，月历网格和空状态继续按剩余内容矩形排布。不要再对
该值应用 `rpxY`，宽度也不得决定纵向控件或行高。组件字体设置作为派生字号的百分比乘数。

- v2 不暴露旧 `widget.editText(...)`；文本编辑统一使用声明式输入节点或
  `control.textInput/textArea`。

### `control` 文本编辑

`control.textInput(spec)` 和 `control.textArea(spec)` 是即时绘制 surface 的兼容入口；新声明式
组件应优先使用 `view.inputControls`。这两个函数仍是
宿主管理文本编辑器。组件在每次 `render` 中提交稳定描述符，宿主继续使用 Direct2D
绘制透明背景、光标、选择、占位文本和 IME 组合下划线；输入值绑定到实例
`storageKey`，函数返回当前字符串。它们不属于声明式节点，也不向
Lua 暴露剪贴板内容或原生窗口句柄。

```lua
local value = control.textArea({
    key = "note",
    storageKey = "text",
    shape = {
        type = "rect",
        x = layout.cu(12),
        y = layout.cu(12),
        width = layout.width() - layout.cu(24),
        height = layout.height() - layout.cu(48),
    },
    placeholder = l10n.tr("lua_widget.note.placeholder"),
    fontSize = layout.fontCu(15),
    maxBytes = 65536,
    liveUpdate = true,
})
```

共同字段为 `key/storageKey/shape`，以及 `placeholder/fontSize/textColor/
placeholderColor/backgroundColor/borderColor/focusedBorderColor/backgroundAlpha/
focusedBackgroundAlpha/borderAlpha/focusedBorderAlpha/radius/padding/
borderThickness/selectAll/liveUpdate/maxBytes`。shape 只接受正尺寸 `rect`；key 和
storageKey 是 1–128 字节有效 UTF-8。颜色是 `0xRRGGBB`，alpha 是 0–1。`fontSize`
省略时默认为 15；传入时必须是有限正数，宿主在渲染前统一限制到 9–96 逻辑像素。
组件可直接传入按行高、页面和用户偏好缩放后的字号；低于 9 或高于 96 的有限正数
不会使组件报错，0、负数、NaN、无穷及非数字仍会被拒绝。此行为从包含该调整的宿主
构建起生效；旧宿主仍要求传入 9–96，不能仅凭同一个开发版本号判断是否支持。
单行 `maxBytes` 默认 4096，多行默认 65536，允许范围 1–65536；粘贴、普通
输入和 IME 提交按编辑后的最终 UTF-8 大小原子接受或拒绝，不会先删除选择再留下
半次修改。旧存储若已经超限仍可删除内容，宿主不会静默截断。

`textArea` 额外支持 `placeholderWhenWhitespace`。两个控件都支持点击定位、拖选、
Shift 选择、Ctrl+A/C/X/V、Escape 恢复焦点前内容；多行 Enter 插入换行、
Ctrl+Enter 提交，滚轮与光标跟随会调整实例内滚动位置。普通文本输入不要求权限，
剪贴板只由宿主在聚焦控件内处理，并没有开放通用剪贴板 API。探测
`view.keyboardNavigation.basic` 后，这两个即时兼容控件也进入所属 desktop/panel
surface 的 Tab 顺序。

探测 `control.inputEvents` 后，这两个即时控件可声明
`events={submit={id="task.add", value=...}}`。`events` 当前只接受 `submit`，绑定只接受
`id/value`；value 沿用 interaction action 的 JSON-like 限制。单行 Enter、多行 Ctrl+Enter
触发一次 `kind="action"`、`action="submit"` 事件，携带 `id/value/targetKey/text/source/surface`。
宿主先提交 storage 绑定并失焦，再投递动作，因而回调可以清空草稿而不会被后续失焦写回。
该键盘提交属于 trusted gesture；同步 submit 回调可调用 `control.focus(key)` 恢复输入焦点，
重新聚焦时读取回调更新后的 storage 值。render、schedule 等非用户操作回调仍不得抢焦点。
点击输入框不要求选中组件外框；同步 submit 仍可恢复本次提交的同一输入框，但不能借此
跳过其他组件、其他控件或其他 surface 的聚焦约束，也不能恢复已隐藏或停用的输入框。
输入法组合期间 Enter 仍留给输入法；多行普通 Enter 仍换行。没有绑定时保留原有提交与失焦行为。
旧宿主不接受此字段，依赖提交动作的组件必须声明 `control.inputEvents` 为 required feature；
可降级组件须在 feature 探测后才传入 `events`。`apiVersion` 仍为 2，不能仅凭相同版本号推断支持。

`control.focus(key)` 只能在直接 click/doubleClick/pointerDown/pointerUp/wheel、
`control.inputEvents` 的键盘 submit、菜单命令
或宿主明确标记的打开回调同步栈中接受；render、panel render、schedule、data.change 和
task.complete 不能抢走键盘焦点。探测 `view.focus.request` 后，key 除文本输入外还可
指向最后一棵成功视图中的任意启用、可聚焦元素，包括普通按钮、列表项和逻辑槽位项；槽位焦点
状态会同步更新。若该操作同时把目标加入界面树，宿主会把
最新一次聚焦请求保留到同一 surface 的下一次成功渲染，并在提交控件后聚焦；若届时
仍未提交目标控件，则清除请求并记录诊断，不会在更晚的无关界面中意外聚焦。返回
`(accepted, error)`，稳定失败码为 `trustedGestureRequired`、`controlNotFound` 或
`hostUnavailable`。对应 feature 为 `control.textInput`、`control.textArea` 和
`control.focus`；通用声明式目标另要求 `view.focus.request`。

`control.blur(key)` 同样只接受上述可信手势同步栈。它只在 key 与当前 surface 中已聚焦的
文本控件完全匹配时提交当前值并失焦，从而清除光标、选择和焦点框；不会误清除其他控件的
焦点。返回 `(blurred, error)`，稳定失败码为 `trustedGestureRequired`、
`controlNotFocused` 或 `hostUnavailable`，对应 feature 为 `control.blur`。

### `schedule`

- `schedule.every(id, milliseconds, options?)`：创建或替换一个重复计划。
- `schedule.after(id, milliseconds, options?)`：创建或替换一个单次计划。
- `schedule.at(id, epochMilliseconds, options?)`：按 UTC epoch 毫秒创建或替换一个
  单次绝对时间计划，最远可设置 366 天；过去时间在下一次宿主唤醒时合并触发。
- `schedule.timeline(id, entries, options?)`：创建或替换一组按绝对时间排列的状态条目；
  `entries` 为 1–64 个 `{ at=UTC毫秒, value=JSON-like值 }`，`at` 必须严格递增且
  最远不超过 366 天。
- `schedule.cancel(id)`：取消计划，存在并取消时返回 `true`。

ID 为 1–128 字节，每个实例最多 32 个计划；周期请求范围是 1 ms–24 小时，
宿主最小实际周期为 100 ms。跨过多个重复截止时间时只分发一个
`event.kind == "schedule"` 事件，并通过 `now`、`missed` 和 `coalesced` 报告实际分发
时间与合并结果。
timeline 跨过多个条目时也只分发最新到期值，并额外返回 `value`、一基
`timelineIndex`、`timelineCount` 和 `timelineEnded`；`missed` 是本次省略的较早
条目数。所有条目的 value 合计最多 256 个节点、8 层和 16 KiB 字符串，语义与
`SnowStateValue` 一致。
`options.whenHidden` 支持 `pause`、`throttle`（默认）和 `continue`。pause 隐藏时不
保留宿主唤醒，恢复后只发送一个合并事件并报告 `missed`；throttle 隐藏时使用
5000 ms 最小周期；对绝对时间 timeline，throttle 与 continue 都保留绝对截止时间。
卸载、热重载和关闭会自动取消实例计划。

`schedule.timeline` 的 `options.reload` 可为 `none`（默认）或 `atEnd`。`atEnd` 不会
直接重跑 Lua；最终事件会设置 `reload=true`，组件应在事件回调中发布下一组 timeline。
它对应 feature `schedule.timeline`。`schedule.at` 对应 feature `schedule.absolute`；
系统时钟在宿主重新计算截止时间时会重新投影到单调时钟，避免用可回拨的 wall clock
计算经过时长。预览执行使用固定虚拟 wall/monotonic 时钟；schedule 会完成参数校验并
登记到预览实例，但不创建系统计时器或自行推进时间，对应 feature
`time.previewClock`。已移除的 `onTimer` 不进入正式 VM；组件不得依赖清单
`refreshIntervalMs` 过渡事件。

### `animation`

- `animation.requestFrame(id)` 请求一次宿主合并的下一帧事件，成功返回 `(true, nil)`。
  具备 `animation.frame.delay` 时可传第二个参数 `delayMs`（整数 0–3600000），
  指定最短等待毫秒数。同名请求采用最早截止时间，省略或传 0 仍请求下一帧。
  长间隔计时请使用 `time.monotonic()`，事件的 `deltaMs` 仍有上限。
- `animation.cancelFrame(id)` 取消尚未分发的同名请求；确有请求被取消时返回 `true`。

ID 必须是 1–128 字节有效 UTF-8；同名请求在同一帧内合并，每实例最多同时保留 16 个
不同 ID。宿主默认按约 16 ms 的更新间隔分发 `event.kind == "frame"`；动画更新上限、
节能策略和调度延迟可能延后投递，不保证固定帧率。事件提供 `id`、单调时钟
`now` 和相对同一 ID 上一帧的 `deltaMs`；首帧和隐藏后恢复的首帧为 0，过长间隔
封顶为 1000 ms。宿主只保留最近使用的 64 个 ID 的时间历史，淘汰后的 ID 再次使用时
`deltaMs` 从 0 开始。一次请求只产生一次事件，组件必须在 frame 事件中再次调用
`requestFrame` 才会继续，因而不会创建永久隐式 60 FPS 循环。

`now/deltaMs` 保持真实经过时间及上述 1000 ms 封顶规则，不乘宿主动画速度倍率；组件应按
时间推进自制动画，不能依赖每次回调固定移动一段距离来维持速度。

隐藏、卸载、热重载和宿主关闭会立即取消请求且不补帧；预览不启动真实计时器，系统启用
“减少动态效果”时也拒绝逐帧回调。稳定失败码为 `hidden`、`reducedMotion`、
`previewUnavailable`、`quotaExceeded`、`hostUnavailable` 或 `apiVersion`。此 API 不要求
权限，对应 feature `animation.frame`；它只适合短时即时视觉更新，低频刷新仍应使用
`schedule`，系统状态、媒体和音频数据仍应使用按需 `data.subscribe`。

宿主“始终开启”不取消这里的系统 `reducedMotion` 拒绝；“关闭动画”也不新增拒绝码或取消
已接受的第三方请求。它们控制的宿主视觉效果范围见“宿主动画偏好”。

### `data`

按需数据源包括 `system.cpu`、`system.cpu.telemetry`、`system.memory`、`process.summary`、`system.gpu`、`system.power`、`system.screenTime`、
`system.network.status`、`system.network.traffic`、`system.storage.volumes`、
`system.storage.io`、`system.display.topology`、`system.display.current`、
`audio.output.default`、`audio.output.volume`、`audio.output.analysis`、
`media.sessions`、`media.current`、`media.timeline`、`media.artwork`、`desktop.items`、
`desktop.selection`、`desktop.changes`、`desktop.pages`、`calendar.events` 和
`calendar.selectedDate`、`app.indexStatus`，以及 `filesystem.watch`、`clipboard.changes`。在 `setup` 或模块
入口创建订阅，不要在每次 `render` 中重复订阅。

`system.screenTime` 受 `system.screenTime.read` 保护，返回今日的 `enabled`、
`totalSeconds`、24 项的 `hours` 和最多 8 项的 `apps`。每项应用包含
`name` 和 `seconds`。支持 `data.system.screenTime.appIcons` 的宿主在成功解析图标后
提供可选的 `apps[].icon`。在当前渲染内将它传给 `draw.image`；该句柄不包含路径或应用
标识，不能持久化。旧宿主或图标不可用时该字段省略。

```lua
local cpu

local function setup()
    cpu = data.subscribe("system.cpu", {
        maxAgeMs = 1000,
        whenHidden = "throttle",
    })
end

local function render()
    local snapshot = cpu:value()
    if snapshot.available then
        draw.text(12, 12, string.format("CPU %.1f%%",
            snapshot.value.usagePercent))
    elseif snapshot.warmingUp then
        draw.text(12, 12, "CPU …")
    end
end
```

`data.subscribe(topic, options?)` 返回句柄。`options.maxAgeMs` 为 1–86400000，
表达请求采样周期；快照在连续错过下一次完整采样机会后才标记 `stale=true`，
不会因为线程调度比请求周期晚几毫秒而短暂过期。CPU 最快 500 ms，内存和进程摘要最快 1000 ms，
电源、存储卷和显示拓扑最快 2000 ms；存储 I/O、默认音频端点和主音量最快
1000 ms；`media.sessions` 最快 500 ms，`media.current`、`media.timeline` 和
`media.artwork` 最快 100 ms；桌面和日历事件 topic 最快 100 ms，
音频分析最快 16 ms。`whenHidden` 可为
`pause`、`throttle`（默认）或 `continue`；
当前系统 provider 不承诺后台 continue，因此会收敛为隐藏 throttle。
`handle:value()` 返回
`available/value/timestamp/stale/warmingUp/error` 包络，CPU value 包含
`usagePercent/logicalProcessors/name`，内存 value 包含
`totalBytes/usedBytes/freeBytes/commitLimitBytes/commitUsedBytes/commitAvailableBytes/usagePercent`，电源 value 包含
`acPower/charging/saver/batteryPercent/estimatedRemainingSeconds?`。CPU 首次
差分采样可能暂时 `warmingUp=true`；无电池设备返回
`available=false,error="notPresent"`。`handle:unsubscribe()` 主动释放；卸载、
热重载和关闭也会自动释放。

`system.cpu.telemetry` 对应功能标记 `data.system.cpu.telemetry`，沿用 `system.performance.read` 权限，
最快每 2 秒采样一次。字段按设备支持情况分别返回。`temperatureCelsius` 读取已安装兼容 Intel 平台驱动公开的
处理器域温度，多处理器域取有效读数的最高值。`frequencyMHz` 来自 Windows 处理器频率计数器。
`packagePowerWatts` 为 Windows 所公开 RAPL CPU 封装计数器的瓦数之和。
全部字段不可用时返回 `available=false,error="notPresent"`。普通 `system.cpu` 订阅继续提供使用率，
无需启用此采样。预览返回固定的模拟读数。

`data.system.power.details` 在 `system.power` 中追加按设备可用性返回的电池字段。
`powerWatts` 是电池端充放电功率，充电为正，放电为负。`voltageVolts` 是电池端电压。
功率与电压均可用时，`currentAmps` 由两者相除得到，并保留方向。
其余可选字段为 `temperatureCelsius`、`remainingMilliwattHours`、
`fullMilliwattHours`、`designMilliwattHours` 和 `cycleCount`。
这些详情来自 Windows 电池设备接口。宿主在识别出单个系统电池时提供逐设备字段，
设备未上报字段时省略。相对容量或相对速率不换算为绝对单位。

`data.system.network.traffic.interfaces` 在 `system.network.traffic` 中追加 `interfaces[]`。
每项包含会话内标识 `id`、Windows 显示名称 `name`，以及可用时的
`downloadBytesPerSecond` 和 `uploadBytesPerSecond`。新接入或计数重置的接口须先建立基线。
`observedReceivedBytes` 和 `observedSentBytes` 是当前宿主进程实际采样到的有效增量之和，
同一进程内单调递增。宿主重启会清零，暂停采样的时段可能缺失。原有总速率字段继续汇总已连接接口。

`data.system.storage.io.disks` 在 `system.storage.io` 中追加 `disks[]`，每项含当前拓扑中的
磁盘编号 `id`（字符串）、显示名称 `name`，以及可用时的 `readBytesPerSecond`、
`writeBytesPerSecond`、`busyPercent` 和 `temperatureCelsius`。移除磁盘或重启后编号可能重新分配。
温度来自 Windows 存储设备查询，设备未上报时省略。原有速率字段仍是总量，忙碌率仍取最忙物理磁盘。

能力 `data.subscription.history` 为订阅句柄增加只读 `handle:history(options?)`，API 版本仍为 2。
支持 `system.cpu`、`system.memory`、`system.gpu` 和 `system.network.traffic`，
沿用该主题的读取权限，不启动额外采样。内存和 GPU 历史分别用新增能力
`data.system.memory.history`、`data.system.gpu.history` 探测；早期只有基础历史能力的宿主仅支持 CPU/网络。
若宿主已有其他监控消费者，创建订阅后即可读取共享缓存；无缓存时返回空数组。
返回 `points, error?`：最多 61 个点，按时间递增，每秒最多一个点，限定最近 60 秒。
每点包含 Unix 毫秒 `timestamp`、读取时的 `ageMs`，以及可选的 `value/secondary`。
CPU、内存、GPU 的 `value` 为 0–100 百分比，其中内存为已用物理内存占比；
网络的 `value/secondary` 分别为下载/上传字节每秒。
GPU 订阅必须启用 `includeDetails=true`，并调用 `handle:history({adapterId=id})`，
其中 `id` 来自 `value.adapters`；可接受宿主已确认的逻辑别名，读取其当前物理显卡对应的同一条历史。
不同显卡独立缓存，不提供隐式首选显卡或合计值。其他三个主题使用无参 `history()`。
缺失值代表采样不可用，绘图应保留断点；不能将其补零或插值成有效样本。
组件可使用 `time.monotonic() - point.ageMs` 定位横轴，避免混用时钟。
预览返回空数组，不读取实时历史；取消订阅后返回空数组和 `unsubscribed`，
权限不足返回 `permissionDenied`，不支持的主题返回 `historyUnavailable`。
GPU 未启用详细订阅时返回 `detailsRequired`，未提供显卡时返回 `adapterRequired`，
显卡不在当前快照中返回 `adapterNotFound`。选项非表、`adapterId` 非字符串/为空/超过 1024 字节，
或给非 GPU 主题传入显卡选择时返回 `invalidHistoryOptions`。这些错误均伴随空数组。
此方法不保存持久历史；最后一个消费者停止后的缓存生命周期由宿主采样器管理。
发布依赖此能力的组件前应先发布宿主。兼容旧宿主及同版本早期构建时，
将能力列入 `optionalFeatures`，先用 `widget.hasFeature` 探测，再退回组件自己采集的历史。

```lua
if widget.hasFeature("data.system.gpu.history") then
    -- gpu is an existing includeDetails=true subscription; selected.id comes from its adapters.
    local points, reason = gpu:history({adapterId=selected.id})
end
```

所有轮询采样 provider 都在 API 层统一稳定包络语义：数值、速率和仍处于可用态的
value 会逐样本更新；从可用态进入 `warmingUp`、不可用或错误态时，必须连续两次采样
得到相同包络后才发布，单次异常采样继续返回上一份稳定 value 并刷新时间戳；恢复到
可用态立即发布。桌面、日历、应用索引和文件监听等事件驱动 topic 直接发布权威事件，不人为延迟；
权限撤销同样立即生效，不参与采样稳定。

`system.network.status` 在操作系统网络变更通知可用时维护共享状态缓存，
按请求周期发布快照并更新时间戳；发生通知时在下一次采样重新查询，并至少每 30 秒校验一次。
通知不可用或查询失败时按请求周期重新查询，不缓存错误。连接状态变化仍使用两次采样确认。

`process.summary` 受独立的 `process.summary.read` 保护。value 的 `processes` 固定最多
12 项，按总机器 CPU 占比、private bytes 和 working set 排序；每项只含进程生命周期内
稳定的 opaque `id`、用于显示的可执行文件基本名、0–100 的 `cpuPercent`、
`workingSetBytes` 和 `privateBytes`。`observedCount/truncated` 明确报告宿主实际可查询的
候选是否被截断。首轮尚无 CPU 差分基线时返回内存排序并标记 `warmingUp=true`；该高风险
topic 隐藏时强制暂停，最后一个可见订阅释放后立即停止枚举并清除快照。它不返回 PID、路径、命令行、窗口标题、用户名、token、
进程内存内容或任何控制句柄，受保护/不可查询的进程也不会伪造成零值条目；预览只返回固定
模拟进程。

GPU value 的 `adapters` 是数组；每项包含不透明 `id`、显示 `name`、
`usagePercent`、`dedicatedMemoryBytes/dedicatedUsedBytes` 和
`sharedMemoryBytes/sharedUsedBytes`。`usagePercent` 使用 Windows GPU Engine 计数器，
按 adapter LUID、物理 GPU 和引擎编号累加同一引擎的各进程占用，再取该 adapter 最忙
引擎的百分比（0–100）；不同引擎可并行工作，不能跨引擎相加，也不按引擎类型合并。
两个容量来自 DXGI adapter 描述；两个 used 字段
分别来自 Windows `GPU Adapter Memory` 的 Dedicated Usage 和 Shared Usage，并按
adapter LUID 归属，不能把核显 LOCAL segment 当作专用显存。宿主不会只返回第一块
GPU；adapter `id` 在同一 Windows 会话内不随枚举顺序改变，不能作为跨重启硬件标识。
首次 PDH 差分样本为 `available=false, warmingUp=true`；没有与当前 adapter 匹配的
有效占用样本或显存计数器不可用时，快照为不可用状态，不把整次采样失败表示为 0%。
最后一个 GPU 订阅释放后会关闭 PDH
query，不会因 CPU、内存或网络仍有订阅而继续采样 GPU。

支持 `data.system.gpu.identity` 的 1.0.8.0 构建会在拓扑刷新时读取 Windows 的物理
适配器身份，只把已确认完整硬件 PnP key 相同、且各自仅含一个物理 GPU 的逻辑别名
合成一项；同型号不同物理设备、身份查询失败和多物理 GPU 的 linked adapter 保留独立项。
组内优先选择支持渲染的适配器，并稳定按 LUID 决定同等候选；不按名称、负载或计数器
是否可用判断重复。容量与读数只来自选中的 LUID，不把别名的容量或计数相加。
这会改变旧宿主可能返回的重复条目数量及其中保留的 `id`，API v2、权限和原有字段不变。
完整 PnP key 仅在宿主内部使用，不公开设备路径、PCI 实例序列或永久硬件标识。

1.0.8.0 新增可选 feature `data.system.gpu.details`。同版本早期构建可能没有此能力，
必须先用 `widget.hasFeature("data.system.gpu.details")` 检测，才能传入
`data.subscribe("system.gpu", { includeDetails = true })`；参数只接受 boolean，默认 false。
API v2、原有权限和采样频率不变，普通订阅保持上述整体有效性及原有字段。
详情订阅复用相同采集，在已识别到适配器时即可返回 `available=true` 和 `value.adapters`，
即使部分或全部计数器暂不可用；权限拒绝、无设备、无快照仍不返回 value。
`warmingUp`、`stale`、`error` 继续报告采样状态。每项额外包含：

- `usageAvailable`：占用读数是否有效，预热期间为 false。
- `dedicatedUsageAvailable`、`sharedUsageAvailable`：两个显存 used 字段分别是否有效。
  false 时不可使用相应数值；true 的 0 是测得的空闲／零用量。容量仍来自 DXGI，不能因 used 不可用就把容量误认成 0。
- `engines`：有效占用区间的数组，包含 `physicalIndex`、`engineIndex`、`type`、`usagePercent`。
  身份使用适配器 id＋两个编号；类型仅为显示标签，允许为空或重复。预热或占用无效时数组为空。
- `aliasIds`：支持 `data.system.gpu.identity` 时提供的可选字符串数组，列出当前共享
  GPU sampler 生命周期内已证明属于同一物理 GPU 的其他不透明 adapter ID，排除当前
  `id`，无别名时为空。拓扑刷新后仍保留已观察到的别名；最后一个 GPU 消费者释放采样器
  或宿主退出后清除，不承诺跨重启或未观察过的旧 ID 能被映射。预热不清除此身份信息。

- `temperatureCelsius`：支持 `data.system.gpu.temperature` 且可读取当前单物理显卡的
  WDDM 主温度传感器时返回，单位为摄氏度。

这些新增字段只在 includeDetails=true 时出现。新组件设置 `minHostVersion="1.0.8.0"`，
并将 feature 列入 optionalFeatures 后检测；缺少能力时使用旧订阅，不传新参数。
指定 GPU 应先精确匹配 `id`，没有匹配时再检查可选 `aliasIds`，成功后可把已保存的
选择迁移到该项当前 `id`。不要按数组下标或名称迁移；没有身份依据的失效显式选择应提示
不可用或重新选择，不能静默改选另一块卡。支持别名迁移的组件设置最低宿主版本并检测
`widget.hasFeature("data.system.gpu.identity")`，同时允许字段缺失；同版本早期构建或旧宿主
只能精确匹配旧 `id`，可能仍显示重复物理设备，不可在组件侧按同名或无读数擅自删除。
全部 GPU 的占用是所有有效适配器的最大值，显存是有效适配器的 used／容量之和；有缺失项时应明确标记部分数据。
详情订阅不增加 PDH 查询或采样线程；物理身份只在既有拓扑刷新时查询，不随每个订阅或
每次计数采样重复枚举。原始计数器和状态码使用独立 gpu-diagnostics CLI 导出。

`system.gpu.telemetry` 需要 `system.performance.read` 和可选能力
`data.system.gpu.telemetry`，最快每 2 秒采样一次。有订阅时读取已安装的兼容
NVIDIA 驱动。返回的 `adapters` 通过 `id` 与 `system.gpu` 对应，提供各自可选的
`powerWatts`（瓦）和 `frequencyMHz`（图形核心时钟，兆赫）。驱动未提供任何适用读数时，
数组为空。温度仍通过 `system.gpu` 的详情读取。

网络 status value 包含 `connectivity`（`none/local/internet`）、`transport`
（`none/ethernet/wifi/cellular/other`）、`costKnown/metered/roaming/overLimit`。
宿主会对 status 的语义变化做两次连续采样确认：首次状态立即发布，后续只有连续两次
采样得到相同的新语义才切换；单次相反或异常采样继续返回上一稳定语义，但使用本次
采样时间戳保持快照新鲜。权限撤销仍由授权层立即生效，不经过此稳定处理。
traffic value 包含 `connected/receivedBytes/sentBytes/downloadBytesPerSecond/
uploadBytesPerSecond`。累计字节和速率来自当前已连接的接口，排除回环接口和 Windows
标记为 `FilterInterface` 的筛选器接口。速率按接口 LUID 分别差分后求和，单位为字节每秒。
新加入、重连或计数器重置的接口先建立基线，不把其历史累计量计入速率。
首次差分样本为 `available=false, warmingUp=true`；没有已连接接口时返回
`available=true, connected=false` 和零速率。
虚拟接口仍包含在上述范围内，该合计不等同于去重后的互联网流量。状态和流量是两个独立
topic；只订阅状态不会启动流量差分采样。两者都不会返回 IP、MAC、SSID、BSSID
或主机名。

存储卷 value 的 `volumes` 是当前可访问挂载卷数组。每项包含不透明 `id`、
`displayName/mountPoint/kind/capacityBytes/freeBytes/capacityAvailable/removable/readOnly`；
`mountPoint` 只用于显示，不能作为文件 API 的路径或授权句柄。空光驱等无法读取
容量的设备以 `capacityAvailable=false` 表示；宿主不会为了刷新快照同步访问远程卷，
避免断开的网络映射拖住其他共享 provider。预览使用固定模拟卷，不枚举开发机。

存储 I/O value 的 `readBytesPerSecond`、`writeBytesPerSecond` 是所有物理磁盘的总吞吐；
`busyPercent` 为最忙物理磁盘的活动时间百分比，按各盘 `100 - % Idle Time` 取最大值，
范围 0–100，排除 `_Total` 实例。它不代表队列长度或磁盘吞吐容量利用率。
快照不包含磁盘序列号或文件路径。
首次 PDH 差分样本为 `available=false, warmingUp=true`；最后一个 I/O 订阅释放后立即关闭该 PDH query，
不会因卷列表或其他系统 topic 仍有订阅而继续采样。

显示拓扑 value 的 `displays` 是所有活动显示器数组；每项包含不透明 `id`、显示
`name`、`primary`、逻辑 `bounds/workArea`、像素 `pixelBounds/pixelWorkArea`、
`dpiX/dpiY/scale/refreshHz/orientation`，以及 `hdrKnown/hdrSupported/hdrEnabled`。
Windows 无法报告高级颜色状态时 `hdrKnown=false`，不能把两个 false 当成设备明确
不支持 HDR。预览返回单个固定显示器，不读取开发机拓扑。

`system.display.current` 使用同一份共享显示元数据，但按订阅所属实例的 surface
边界选择当前显示器，value 通过 `display` 返回单项 `SnowDisplayDataValue`。组件跨屏
移动后宿主会在下一次拓扑快照匹配新显示器；匹配前返回
`available=false,error="currentDisplayUnavailable"`，不会错误回退到主显示器。

`audio.output.default` value 包含默认 multimedia render endpoint 的不透明 `id`、
Windows 友好 `name` 和 `state`；`audio.output.volume` 包含匹配的 `endpointId`、
0–1 主音量 `volume`、`muted` 和 `minimum/maximum`。没有输出设备时返回
`available=false,error="notPresent"`。这两个 topic 只读取 endpoint 元数据与主音量，
不会启动 loopback、取得 PCM 或暴露原生 endpoint ID；预览使用固定模拟设备。

1.0.8.0 新增以下设备状态主题，沿用 `data.subscribe` 和 API v2。组件必须同时声明
`minHostVersion: "1.0.8.0"`，并通过 `widget.hasFeature("data.<主题>")` 检测功能；同版本
早期构建可能缺少这些 feature。必需能力放入 `requiredFeatures`，可选能力缺失时隐藏
对应入口，不调用未知主题。新主题不改变旧音量、媒体主题及其权限。

| 主题 | feature | 读取权限 | value |
| --- | --- | --- | --- |
| `audio.devices` | `data.audio.devices` | `audio.devices.read` | `devices[]`：`id/name/direction/state/isDefault/available`，输入与输出端点 |
| `audio.input.volume` | `data.audio.input.volume` | `audio.input.read` | `endpointId/volume/muted/minimum/maximum`，默认麦克风音量，不采集录音 |
| `system.display.brightness` | `data.system.display.brightness` | `system.display.read` | `monitors[]`：`id/name/kind/available/brightness?/error?`；亮度为 0–100 |
| `network.wifi` | `data.network.wifi` | `network.wifi.read` | `interfaces[]`，各网卡独立的开关、网络与保存配置列表 |
| `bluetooth.devices` | `data.bluetooth.devices` | `bluetooth.read` | `radios[]`、已配对 `devices[]`，连接能力与可选电量 |
| `system.power.plans` | `data.system.power.plans` | `system.power.read` | `plans[]/activePlanId/modeSupported/acMode?/dcMode?` 与可选电池状态 |

`system.power.plans.charging` 是追加的可选布尔字段。仅在电池存在且 Windows 已报告状态时提供；
未知或无电池时省略。API v2、权限和原有字段保持不变，不要求提高旧组件的最低宿主版本；
读取此字段的组件须区分 `nil` 和 `false`，对同版本早期宿主缺字段采用未知状态回退。

输入/输出设备和麦克风的读取权限独立于音量控制。Wi-Fi、蓝牙权限涉及网络名称与设备
标识，按个人数据申请；`network.internet` 或 `audio.output.read` 不隐含这些权限。
字段类型见随附 Lua 类型库。所有 ID 只作为所属主题的设备令牌使用，不解析其格式；
亮度端点 ID 与显示拓扑 ID 不等价。移除设备后应丢弃旧 ID，重新读取列表。

`system.display.brightness.monitors` 按完整显示器设备实例合并已确认对应同一物理屏幕的
WMI/DDC 记录：优先选择可用端点，同样可用时优先内置屏 WMI。名称取友好硬件名；
同名但身份不同的真实屏幕保留，无法证明对应关系的端点也保留，不按名称或数组位置去重。
合并只影响返回的记录集合，不删除底层控制端点：当前设备仍存在时，先前读取的 DDC/WMI
令牌仍可交给 `system.display.setBrightness`，按原端点执行并验证真实结果。失败或不支持
仍报告错误，不借另一端点的数值声称成功。端点令牌不是可跨拔插持久化的物理显示器 ID；
列表、数量和主记录 ID 可能随设备状态变化，组件应使用最新快照并处理目标消失。
端点退出当前枚举后，其令牌失效；随后占用相同枚举位置的设备不会继承该令牌。
早期宿主可能把同一物理屏幕的端点分别返回，组件应允许重复名称和可变列表数量，不能依赖
去重后的固定项数。此修订不增加字段、feature，不提高 API v2 或主题原有最低宿主版本；
不代表依赖旧重复记录行为的组件已经完成实机兼容验证。

订阅 Wi-Fi 只读取 Windows 缓存，不触发主动扫描；网卡 `networks` 包含
`id/ssid/signal/security/connected/connectable/profileName?`，`profiles` 包含
`name/managed`。不提供已保存密码。无线/位置权限拒绝返回 `accessDenied`；不要把
空列表或缺失字段显示为“无线已关闭”。企业认证和受策略管理的配置交给 Windows。
蓝牙只列已配对设备，`canConnect/canDisconnect` 表示本机后端支持的操作；不支持的
设备管理和新配对交给系统设置，电量未知时省略 `batteryPercent`。
关闭的无线电仍以 `available=true, enabled=false` 出现在 `radios[]`，可请求重新开启；
硬件禁用或状态未知的无线电其 `available=false`。关闭时不扫描设备，`devices[]` 为空。
已成功读取无线电、但已配对设备列表读取失败时，保留 `radios[]`，信封 `available=true`
且现有 `error` 报告失败，不能据此把空 `devices[]` 当成没有配对设备。
无线电本身读取被拒绝、取消或超时仍报告不可用，不沿用旧身份。字段和 API v2 保持兼容。

这些主题与原生控制中心共享同一设备采样，不因增加组件重复扫描。音频主题最短
1000 ms，其余最短 2000 ms；隐藏与卸载遵循订阅生命周期，Wi-Fi/蓝牙无消费者时
立即释放订阅。`available=false` 时不返回伪造的 0 值；逐设备也须检查 `available`。
离线预览使用固定设备、网络和电量，不访问真实硬件；empty 预览使用空设备列表，
麦克风状态为不可用。

`audio.output.analysis` 使用独立 WASAPI loopback 线程。默认 value 返回 128 点
`waveform`、64 个 `spectrum` bin、`rms/peak/silent/deviceChanged`、不透明
`endpointId` 及源 `sampleRate/channels`。waveform 已下混为 mono 且限制在 -1–1，
频谱使用 20 Hz 至 8 kHz（受分析窗分辨率和源 Nyquist 频率限制）的对数频带，使低频占据
更多可视宽度并减少高频柱数；低频、中频和高频仍按听感展开。频谱和电平限制在 0–1。
Lua 不取得 PCM、无限历史或每进程音频。

订阅可通过 `features` 选择 1–4 个不重复的 `waveform/rms/peak/spectrum`；未选择的
派生字段不会出现在 value 中。`waveformPoints` 为 16–256，`spectrumBins` 为 16–128，
并且只能在相应 feature 启用时提供。`updateHz` 为 1–60 的整数，与 `maxAgeMs` 互斥；
两者都是投递频率上限请求，而非硬实时保证。该高风险 topic 强制
`whenHidden="pause"`。宿主在所有已授权可见订阅间取特征并集、最大点数和最高刷新率，
只运行一条捕获/分析管线，再按每个订阅的配置裁剪字段和降采样。

音频变化触发的宿主重绘按各订阅自己的间隔限频，并与同实例的下一次宿主动画帧
合并；调度延迟可能使实际投递频率低于请求值。取消命名动画或启用 reducedMotion
不会取消已排队的数据刷新；隐藏会清理排队刷新，重新可见后重新接收更新。
主动读取快照仍取得最新共享样本，`updateHz` 不限制组件因交互或其他动画而重绘。
稳定静音且数据内容、设备和可用状态完全相同时，宿主可合并重复自动重绘；
快照时间戳仍按采样推进。组件自身的动画应使用动画或定时 API，不依赖相同静音样本充当心跳。

四个媒体 topic 受 `media.read` 保护，并在同一 provider 采样周期内合并读取：
`media.sessions` value 返回最多 32 个会话和当前会话的不透明 ID，`media.current`
value 通过 `session` 返回当前会话，`media.timeline` value 通过 `timeline` 返回当前
时间线。每个会话包含受限到 4096 字节的 `sourceName/title/artist/album`、播放状态、
逐动作 `can*`、相对 `positionMs/durationMs` 和 seek 范围；没有当前会话时 current
和 timeline 返回 `available=false,error="notPresent"`，会话列表则是可用的空数组。
会话可选字段 `shuffle`、`repeatMode`（`none/track/list`）和 `playbackRate` 返回
SMTC 实际报告的状态；时间线也携带同一样本的 `playbackRate`。Windows 未报告时字段为
`nil`，不能把它解释为关闭随机、无循环或 1 倍速。倍速只返回有限正数。状态和控制能力
相互独立：显示可操作控件前检查对应 `canToggleShuffle/canChangeRepeatMode/
canChangePlaybackRate`，执行时再次检查会话 ID、权限与能力；设置成功后仍以订阅回读
为准。此为 API v2 的可选增量，不提高 `apiVersion`；旧宿主和同版本早期构建可能不含
这些字段，调用方必须按字段类型降级，不依赖 `minHostVersion` 推断字段存在。
会话 ID 绑定宿主当前识别的原生会话，不由应用名称或列表位置推导。列表重排保持现存
会话的 ID；已退休会话的 ID 不会指向后来出现的会话，也不能跨宿主重启复用。
`media.artwork` 只返回当前会话的 `sessionId`、临时 `image` resource handle 和不超过
512×512 的 `width/height`。宿主在工作线程读取最多 4 MiB 的编码数据，拒绝边长超过
16384 的源图，并解码为有界 PBGRA 像素；Lua 不取得编码原图、缓存路径或像素字节。
该句柄可直接传给 `draw.image` 或 `view.image.source`，最后一个订阅取消后对应 CPU/GPU
缓存立即清除，因此不应持久化句柄。媒体身份改变时，宿主先发布一次
`available=false,error="notPresent"` 并重新读取封面，避免把仍在更新的旧缩略图绑定到新媒体；
组件应在这个短暂过渡中显示占位内容。无封面使用 `notPresent`；读取、查询、解码、尺寸等
失败分别使用稳定错误码。预览返回固定 64×64 模拟封面，不读取开发机媒体状态。

以下三个桌面项目 topic 受 `desktop.read` 保护且由宿主变更事件驱动，不启动轮询线程。
`desktop.items` 返回最多 2048 项，`desktop.selection` 返回最多 512 项；每项只有
稳定宿主引用 `id` 和 `title/source/type/selected` 展示字段，不向 v2 返回绝对路径。
`title` 为显示标题，快捷方式隐藏末尾的 `.lnk`（包括映射文件夹中的项目）；
隐藏后缀不改变宿主引用或实际文件名，组件应使用 `id` 识别项目。
`desktop.changes` 返回单调 `revision` 与最长 64 字节的宿主 `reason`，用于判断何时
重新读取列表。预览使用固定项目；取消最后订阅时没有后台 worker 或系统句柄残留。

`calendar.events` 和 `calendar.selectedDate` 受 `calendar.read` 保护，同样不启动
轮询线程。events 可在订阅选项中同时传入 `fromDate/toDate`（ISO `YYYY-MM-DD`、
闭区间、最长 366 天）；未传时使用当前选中日期前后各 62 天。value 返回实际
`fromDate/toDate`、最多 512 个事件、`revision` 和 `truncated`，事件包含
`id/revision/title/date/allDay/startMinutes/endMinutes/notes/reminderMinutes`。
宿主可将用户添加的只读 ICS 订阅纳入同一结果。跨天订阅日程按本地日期分别显示，
订阅缓存覆盖最近 366 天至未来 730 天。订阅链接和刷新状态由宿主管理。
声明 `data.calendar.events.byId` 后可传入 `eventId`（1–128 字节、无 NUL 的稳定 ID），
与 `fromDate/toDate` 互斥。该模式不限制日期范围，改名和跨年改期后仍跟踪同一日程；
返回相同事件结构、最多一项，`fromDate/toDate` 为空字符串，`truncated=false`。
成功读取但 ID 不存在时返回空 events；权限不足或 provider 不可用仍返回错误状态，不能解释为删除。
此能力需要支持它的宿主；仅比较版本号不能识别同版本的早期构建。
探测 `data.calendar.events.query` 后，还可在范围订阅中使用 `query`（忽略大小写的标题字面子串，
最多 512 字节有效 UTF-8、无 NUL）、`offset`（非负整数，默认 0）和 `limit`
（1–512，默认 512）。宿主先筛选完整日期范围的事件，再按既有稳定顺序分页；
value 额外返回筛选后的 `total`、`hasMore` 和 `nextOffset`。没有下一页时
`hasMore=false`、`nextOffset=total`；下一页使用返回的偏移，
变更日期范围或标题后从 0 开始。`eventId` 与这些查询参数互斥；未传任何查询参数时，
保持原有最多 512 项及 `truncated` 语义。权限不足、不可用或读取失败不能当作空结果。
此能力不增加权限或 API 版本。组件必须先探测 feature；旧宿主和同版本早期构建只能
使用原范围订阅，并如实显示截断限制，不能用本地标题过滤承诺找回未返回的事件。
selectedDate value 返回 `date/revision`。创建、修改和删除日程仍不由这些只读 topic
执行；`calendar.selectDate(date)` 只改变 SnowDesktop 内部共享选中日期，不修改事件，
因此不要求 `calendar.write`。纯 `calendar.dateInfo/addDays` 也不读取用户数据、不要求
权限。对应 feature 为 `calendar.selection` 和 `calendar.dateMath`；预览返回固定日期
和事件。

`app.indexStatus` 受 `app.discovery` 保护，value 返回 `state/revision`。当前宿主
应用索引真实返回 `indexing`、`ready` 或 `unavailable`；缺失时以
`available=false,state="unavailable",error="providerUnavailable"` 明确报告，
应用索引变更推进 revision。该 topic 不携带完整应用目录，搜索结果由有界
`app.search` 任务获取。

CPU、内存和 GPU 受 `system.performance.read` 保护，电源受 `system.power.read` 保护，
进程摘要单独受 `process.summary.read` 保护，
两个网络 topic 受 `system.network.read` 保护，两个存储 topic 受
`system.storage.read` 保护，显示拓扑受 `system.display.read` 保护。
基础两个音频输出 topic 受 `audio.output.read` 保护；分析 topic 单独受
`audio.output.analyze` 保护。分析是高风险 provider：只有已授权且可见的实例持有
订阅时运行，隐藏、撤销、卸载或取消最后一个订阅会立即停止并清空，忽略
`whenHidden="continue"`；预览只返回确定性模拟波形。
需要无权限降级的组件应把对应权限声明在 `optionalPermissions`，并处理
`available=false,error="permissionDenied"`；预览返回稳定模拟值且不会读取本机
状态。对应 feature ID 是 `data.subscribe`、`data.system.cpu`、
`data.system.memory`、`data.process.summary`、`data.system.gpu`、`data.system.power`、
`data.system.network.status` 和
`data.system.network.traffic`、`data.system.storage.volumes` 和
`data.system.storage.io`、`data.system.display.topology` 和
`data.system.display.current`，以及 `data.audio.output.default`、
`data.audio.output.volume` 和 `data.audio.output.analysis`，以及
`data.media.sessions`、`data.media.current`、`data.media.timeline` 和
`data.media.artwork`。
桌面 topic 对应 `data.desktop.items`、`data.desktop.selection`、`data.desktop.changes` 和 `data.desktop.pages`。
日历 topic 对应 `data.calendar.events` 和 `data.calendar.selectedDate`。
应用索引状态对应 `data.app.indexStatus`。

### Desktop pages

桌面导航组件可从 SnowDesktop 1.0.22.0 起使用页面快照。先检查
`snowwidget capabilities` 的 `hostFeatures` 和 `snowwidget system-contract`。
同版本的早期构建也可能缺少能力。先发布支持这些能力的宿主，再分发依赖它们的包。
API 和清单版本均为 2。翻页组件的清单片段如下。

```json
{
  "minHostVersion": "1.0.22.0",
  "requiredFeatures": ["data.subscribe", "data.desktop.pages", "task.start", "task.desktop.pages.switch", "interaction.region"],
  "permissions": ["desktop.pages.read", "desktop.pages.switch"]
}
```

只读组件只需前两项数据能力和 `desktop.pages.read`。两个权限分别控制读取页面名称、顺序及显示状态和手势切换。
内置包、开发包和已安装包都需要用户明确同意。权限范围变化后请在组件设置中重新授权。
必需权限未获准时宿主保留实例并阻止执行。将切换设为可选权限时，使用
`widget.hasPermission("desktop.pages.switch")` 隐藏不可用的操作。
读取权限不包含桌面文件或图标。预览使用固定示例，切换任务返回 `previewUnavailable`。

在 `setup` 中订阅，在 `render` 或 `view` 中读取 `:value()`。页面变更时宿主向每个可见订阅实例发送一次 `data.change`（`topic = "desktop.pages"`，携带新 `revision`）并触发重绘，
隐藏时暂停通知，重新显示时读取当前值。无需定时器。把同一订阅在同一修订下复用的表当作只读数据。
`available` 为真时，`value` 包含 `count`、`fixedCount`、`activeIndex`、`revision` 和按显示顺序排列的 `pages`。
下标从 1 开始，空预览的活动下标为 0。每项提供以下字段。

- `id` 是当前布局会话内的页面身份。重命名、排序或删除前面的页面后仍可识别原页。删除、重载布局或重启后应重新读取，勿持久化。
- `name` 是用户指定的名称，空字符串表示应按 `index` 显示本地化默认名。名称可能重复。
- `displayIndex` 是目标显示器的顺序号。前 `fixedCount` 页为 `fixed`，其余页共享末屏。末屏选中页的 `active` 为真。当前可见页满足 `fixed or active`。

以下示例将可点击区域绑定到绘制时的页面。由组件自己的绘制函数传入页面序号和区域矩形。

```lua
local pages
local function setup()
    pages = data.subscribe("desktop.pages", { whenHidden = "pause" })
    return {}
end

local function pageButton(index, rect)
    local snapshot = pages:value()
    if not snapshot.available then return end
    local view = snapshot.value
    local page = view.pages[index]
    if not page or page.fixed or page.active then return end
    interaction.region({
        key = "page-" .. page.id, shape = rect, cursor = "hand",
        events = { click = { id = "switch", value = {
            pageId = page.id, revision = view.revision
        } } }
    })
end

local function event(context, model, e)
    if not context.preview and e.kind == "action" and e.id == "switch" then
        local taskId, err = task.start("desktop.pages.switch", e.value)
        -- Handle immediate rejection here and task completion in the task event.
    end
end

local function dispose()
    if pages then pages:unsubscribe() end
end
```

把回调接入 `widget.define`。任务只接受同一份快照中的 `pageId` 和正整数 `revision`，
每个实例最多一个在途请求。缺权限或缺少可信手势时立即返回 `nil, "permissionDenied"`
或 `nil, "userGestureRequired"`。成功排队只代表收到请求。执行前会复核实例、授权和映射。
过期快照返回 `staleSnapshot`，固定页、当前页、失效页或桌面正忙返回 `pageUnavailable`。
等待下次绘制和用户操作，避免自动重试。此能力不提供页面编辑操作。

### `task`

当前公开异步媒体动作 `media.play`、`media.pause`、`media.toggle`、`media.stop`、
`media.next`、`media.previous`、`media.seek`、`media.setRate`、`media.setShuffle`、
`media.setRepeat`，
默认音频输出动作 `audio.output.setVolume/setMute`，应用任务
`app.search`、`app.launch`，桌面项目任务 `desktop.search`、`everything.search`、
`shell.openItem`、`shell.revealItem`、`desktop.refresh`、`desktop.pages.switch`，通知任务
`notification.show/update/dismiss/schedule/cancel`，以及本地日历写入任务
`calendar.create`、`calendar.update`、`calendar.remove`、网络请求
任务 `network.request`、外部链接动作 `shell.openUri`、受控设置动作
`system.openSettings`、有界剪贴板任务 `clipboard.read/write/clear`，以及用户选择文件
范围的 `filesystem.pickOpen/pickSave/pickFolder`。设备与电源扩展见下节；
旧任务继续使用既有契约。基础任务对应
feature ID `task.start`、`task.media.control`、`task.audio.output.control`、`task.app.search`、`task.app.launch`
、`task.notification.show`、`task.notification.lifecycle`、`task.notification.schedule`、
`task.notification.structured`、`task.notification.actions`、
`task.calendar.write`、`task.network.request` 和
`task.shell.openUri`、`task.system.openSettings`、`task.clipboard.text`、
`task.clipboard.html`、`task.clipboard.image`、`task.clipboard.image.write`、
`task.clipboard.fileReference`、`task.clipboard.fileReference.write`、
`task.filesystem.picker`、`task.filesystem.access`、`task.filesystem.binary`，以及 `task.desktop.search`、`task.everything.search`、
`task.shell.item`、`task.desktop.refresh`、`task.desktop.pages.switch`。媒体动作要求 `media.action` 权限，而且只能在
`click/doubleClick/pointerDown/pointerUp/wheel`、宿主按钮、菜单命令或由宿主明确
标记来源的打开回调同步调用栈内启动：

```lua
local taskId, err = task.start("media.toggle", {
    sessionId = session.id,
})
if not taskId then
    widget.log("warn", "media task rejected: " .. tostring(err))
end
```

默认音频输出动作要求 `audio.output.control` 和同样的可信用户手势，只作用于调用时
Windows 当前默认的 multimedia render endpoint：

```lua
local volumeTask = task.start("audio.output.setVolume", { volume = 0.65 })
local muteTask = task.start("audio.output.setMute", { muted = true })
```

`volume` 必须是有限数值，宿主在 Core Audio 调用前钳制到 0–1；`muted` 必须是布尔值。
宿主用自己的事件来源 GUID 标记修改，并对同一组件实例的音频修改设置 100 ms 最小
间隔。任务成功值为 `{ accepted = true }`；稳定错误包括 `rateLimited`、`notPresent`、
`audioEnumeratorUnavailable`、`audioEndpointUnavailable`、`audioVolumeUnavailable`、
`audioControlRejected`、`permissionRevoked` 和 `canceled`。该权限不授予非默认设备、
逐进程音频会话、默认设备切换或系统音频策略控制。
探测 `task.audio.output.coalescedVolume` 后，`audio.output.setVolume` 可传
`coalesce=true`，用于滑块拖动和音量滚轮。每次仍须有权限和可信手势；宿主先取消该实例
尚未完成的音量任务，再接纳最新值，任务 ID 仍各自独立，旧任务通过 `canceled` 完成。
后台按至少 100 ms 间隔执行最新音量，输入停止后也会提交最后一值，不要求组件在非可信
`task.complete/schedule` 回调中继续发起控制。已按下且尚未释放的宿主滑块 `change`
属于可信手势；普通悬停移动不属于。取消、卸载和权限撤销仍停止未执行的值。
不传 `coalesce` 或传 `false` 时保留原有并发和 `rateLimited` 行为；旧宿主与同版本早期
构建缺少该 capability 时不得传新参数，应降级为松手提交。此为 API v2 可选增量，
无需提高 `apiVersion`，不能仅凭 `minHostVersion` 判断支持。

#### Rive 动画（API v2 增量能力）

在 `requiredFeatures` 声明 `animation.rive`，在 `resources` 注册 `.riv`。当前开发构建为
`1.0.21.0`，同版本早期构建和已发布的公开构建可能没有此能力。旧解析器无法识别该类型。
社区包应等支持该能力的宿主发布后再发布，并以实际首发版本设置 `minHostVersion`。

```json
{
  "requiredFeatures": ["animation.rive"],
  "resources": {
    "pet": {"type": "rive", "path": "assets/pet.riv"}
  }
}
```

支持 Rive v7 自包含矢量内容，包括路径、填充、描边、线性及径向渐变、剪裁、骨骼、约束、
时间轴和状态机。使用普通源覆盖混合。单文件不超过 2 MiB、16384 个对象及 64 个画板。
使用内嵌 PNG、图像网格或位图蒙皮时，须同时声明
`"requiredFeatures": ["animation.rive", "animation.rive.imageMesh"]`。每个文件最多包含
16 张静态 PNG，单边不超过 2048 像素，总计不超过 4194304 像素，每个网格最多 4096 个三角形。
贴图随 `.riv` 内嵌，沿用原有资源和播放接口。导出时选择嵌入资源并禁用 CDN 引用。
不支持脚本、着色器、字体、音频和外部资源。
包校验检查格式和结构，具体画板及动作在创建播放器时由独立工作进程导入。

```lua
-- 入口求值期间创建。画板、动作及参数名以作者导出的文件为准。
local asset = resource.rive("pet")
local actor = assert(animation.create(asset, {
    artboard = "Kitten", stateMachine = "Play", width = 384, height = 256
}))

-- 在动作或帧事件中修改参数。需要继续播放时再申请下一帧。
local function aim(x, y)
    assert(actor:set({targetX = x, targetY = y, chasing = true}))
    assert(actor:trigger("bat"))
    assert(actor:advance(0))
    animation.requestFrame("pet.play")
end

local function onFrame(event)
    if event.kind == "frame" and event.id == "pet.play" then
        assert(actor:advance(math.min(event.deltaMs, 1000)))
        if actor:status().active then animation.requestFrame("pet.play") end
    end
end

-- 在桌面或浮层绘制回调中读取当前姿态。重复绘制不会推进时间。
local function paint(x, y)
    draw.animation(actor, x, y, 192, 128, 1)
end
```

| 接口 | 约定 |
| --- | --- |
| `resource.rive(name)` | 入口求值时取得清单句柄。`resource.status` 描述资源是否可用，不表示某个动作已经打开。 |
| `animation.create(asset, options?)` | 仅入口求值时调用。默认使用主画板，先选默认状态机，缺少时选首条时间轴。可指定 `artboard` 和 `stateMachine` 或 `animation`，后两者互斥。透明画布的 `width`、`height` 均为 1 至 1024 的整数像素，默认 256。每个组件实例最多 4 个播放器，每个宿主进程最多 16 个。 |
| `player:set(values)` | 一次写入最多 32 个有限数值或布尔值。优先解析默认数据模型的属性路径，其次查找同名同类型状态机输入。先核对所有字段，全部有效才写入。 |
| `player:trigger(name)` | 触发一次数据模型或状态机触发器。调用 `advance(0)` 应用新参数，不额外推进时间。名称和路径最长 127 个 UTF-8 字节。 |
| `player:advance(deltaMs)` | 在事件中按显式时间步长推进 0 至 1000 毫秒。按需申请 `animation.requestFrame`，使用独立的帧名并遵守减少动态效果设置。 |
| `player:seek(timeMs)` | 在 0 至 3600000 毫秒之间采样指定时间轴。状态机不支持跳转。可按实际位移与步长计算循环相位，避免脚掌滑动。 |
| `player:pause()`、`player:resume()` | 暂停期间忽略时间步进，仍可显式定位时间轴。恢复时不会追补暂停时间。 |
| `player:status()` | 返回 `paused`、`active`、`stateMachine`、`width`、`height`、`artboardWidth`、`artboardHeight`。静止状态机收到新参数后应主动推进一次。 |
| `draw.animation(player, x, y, width, height, opacity?)` | 只在绘制回调中使用。画板等比居中到透明画布，画布再映射到目标矩形。保持宽高比可避免拉伸。透明度默认 1。使用宿主现有裁剪、变换和层序，命中区域由组件定义。 |
| `player:close()` | 释放进程和共享画面，可重复调用。回收句柄、卸载和热重载也会释放。 |

播放器不会自行启动定时器。不同表面可绘制同一姿态，由一个表面推进。跨表面更新使用
`widget.invalidate` 并指定目标表面。隐藏或关闭浮层会取消对应帧请求，恢复可见后按需再次申请。
预览可以在入口求值时设参并采样固定时刻。绘制期间禁止修改、推进或关闭播放器。
创建失败返回 `nil, error`，例如 `invalidRive`、`invalidArtboard`、`invalidPlayback`、
`playerLimit`、`workerUnavailable`。操作成功返回 `true`，失败返回 `nil, error`，
例如 `invalidInput`、`rendering`、`invalidOperation`、`timeout` 或 `closed`。

#### 组件音频播放（宿主 1.0.12.0 增量能力）

`resource.audio`、`task.audio.playback`、`audio.playback.events` 是独立 feature。
API/schema 仍为 v2；依赖组件必须声明这些 requiredFeatures 和 `minHostVersion`。
同版本早期构建也可能缺少能力；旧宿主会拒绝新增 audio 资源类型，不能仅靠 Lua
feature 检测让含该资源的包在旧宿主加载。官方社区组件须在支持宿主发布后再发布。

包内音频在 `resources` 声明 `{type="audio",path="assets/sound.wav"}`，
沿用包内安全路径、32 个资源、每资源 8 MiB 和包总大小限制。
入口求值时 `resource.audio("sound")` 创建不透明句柄；`resource.status` 的 ready
表示声明已解析，不代表音频已解码。文件打开、解码和播放在独立工作线程进行，
错误通过任务或播放状态回传，不阻塞渲染。播放只访问本地文件，不访问网络。基础格式为 MP3/WAV；扩展格式见下文。

```lua
local sound = resource.audio("sound")
-- After audio.playback permission is granted, timer events may also play audio.
local taskId, err = task.start("audio.play", {source=sound, volume=0.6, loop=false})
-- Alternatively: {handle=userSelectedFile}, or {handle=selectedFolder,name="song.mp3"}.
-- task.complete.value.playbackId is an opaque ID belonging to this VM.
-- Save it in the instance model in the descriptor's event callback:
-- if event.kind == "task.complete" and event.taskId == model.playTask and event.ok then
--     model.playbackId = event.value.playbackId
-- end
-- After that completion, a later event can control this playback:
task.start("audio.pause", {playbackId=model.playbackId})
task.start("audio.resume", {playbackId=model.playbackId})
task.start("audio.seek", {playbackId=model.playbackId, positionMs=30000})
task.start("audio.setVolume", {playbackId=model.playbackId, volume=0.5})
task.start("audio.setLoop", {playbackId=model.playbackId, loop=true})
task.start("audio.stop", {playbackId=model.playbackId})
```

全部任务要求 `audio.playback`，无需即时手势；用户选择的文件还要求
`filesystem.userSelected.read` 和当前实例可读句柄。包资源 `source` 与文件 `handle`
必须且只能提供一个；`name` 仅接受文件夹的直接子文件名，拒绝路径跳转、备用数据流
和重解析点。宿主在整个播放期固定目录及文件，防止授权后路径替换。
`volume` 为有限 0–1 数值，默认 1；`loop` 为布尔值，默认 false。
组件音量不会修改系统端点或其他组件。每 VM 最多 8 路、宿主最多 32 路。

播放任务成功返回 `{playbackId=...}`，其余成功返回 `{accepted=true}`；
成功表示操作已提交，音频解码仍可能失败。`audio.state` 在 task.complete 后串行投递，
含 `playbackId/status/positionMs/durationMs/volume/loop/error`；status 为
`loading/playing/paused/ended/stopped/error`。位置使用毫秒，未知时长为 0。
活动播放最多每 250 ms 合并一次进度，终态保留；回调不继承用户手势。
自然结束和失败后自动释放，播放 ID 不能持久化。无限循环须显式停止。
后台隐藏继续播放；卸载、禁用、热重载、撤权、关闭自动停止。释放来源文件句柄也会停止。
预览仅返回确定性播放 ID，不打开文件、不发声、不产生真实进度。

稳定错误包括 `invalidArguments`、`invalidPlayback`、`permissionDenied`、
`permissionRevoked`、`invalidReference`、`unsupportedFormat`、`audioOpenFailed`、
`reparsePointDenied`、`notFile`、`seekOutOfRange`、`quotaExceeded`、
`audioPlaybackUnavailable`、`audioPlaybackFailed`、`audioDecodeFailed`、`canceled`。
提示音应默认关闭并提供设置开关；拒绝播放权限时计时、计数等主功能应继续可用。

声明 `audio.playback.formats.extended` 后可依赖宿主识别 FLAC、M4A/M4B（AAC 或 ALAC）、
AAC/ADTS、WMA、Ogg/OGA、Opus，文件选择与包内音频资源使用相同的格式表和容器头校验。
实际解码依赖 Windows 原生媒体能力；Ogg/Opus 等可能需要系统媒体扩展，损坏文件、受 DRM
保护或系统不支持的编码仍可能失败。不会自动下载安装解码器。包内资源仍受 8 MiB 上限约束。

音乐播放器可按需声明四项新增 feature：`audio.playback.metadata`、
`audio.playback.systemMediaControls`、`audio.playback.rate`、`audio.playback.mode`。
API 仍为 v2；宿主 1.0.12.0 的早期构建可能尚无这些能力，组件应声明 requiredFeatures
或提供能力检测降级。官方社区播放器应在支持宿主发布后再发布。

`audio.play` 可选 `readMetadata=true` 读取标签标题、艺术家、专辑和封面；可选
`systemMediaControls=true` 为本路播放创建 Windows SMTC 会话，也读取本地标签供系统显示。
两者均默认 false，短提示音无需创建系统媒体会话。标签缺失或读取失败不影响播放，标题回退为
不含扩展名的文件名；封面不存在、过大或无法解码时 `artwork` 为空，不返回文件路径。
封面编码最多 4 MiB，源边长最多 16384，输出最长边 512，复用实例隔离的运行时图片缓存，
可以直接用于 `view.image`。元数据与封面读取在音频工作线程执行，各异步步骤有 2 秒时限。

`audio.play` 还支持 `playbackRate`（有限数 0.25–4，默认 1）、`shuffle`（布尔，默认 false）、
`repeatMode`（`none/track/list`，默认 none）。`repeatMode` 与旧参数 `loop` 互斥；
旧 `loop=true` 仍表示原生单曲循环。新增控制任务：

```lua
task.start("audio.setPlaybackRate", {playbackId=id, playbackRate=1.5})
task.start("audio.setPlaybackMode", {playbackId=id, shuffle=true, repeatMode="list"})
```

`track` 在原生播放器循环当前音频；`shuffle/list` 同步 SMTC 状态，随机选曲和列表推进由组件实现。
`audio.state` 增加 `title/artist/album/artwork/playbackRate/shuffle/repeatMode/systemMediaControls/canSeek`。
`canSeek` 反映当前原生媒体能否跳转，未知时长或不支持跳转时组件应禁用进度操作。
系统播放、暂停和进度控制由原生播放器处理，再通过状态事件同步组件。
系统切歌、随机、循环和倍速请求通过 `audio.command` 传回当前实例，包含 `playbackId` 和
`command=next/previous/setShuffle/setRepeatMode/setPlaybackRate`；后三种请求分别带
`shuffle/repeatMode/playbackRate`。组件应执行自己的选曲或对应控制任务，再更新自身模型。
命令有界排队，不与进度合并，不赋予可信手势；必须匹配当前播放 ID，忽略旧曲目迟到事件。
停止、自然结束、错误、卸载、撤权和关闭时销毁对应 SMTC 会话。


#### 设备与电源写任务（宿主 1.0.8.0 起）

以下十九项是 API v2 的增量任务，成功值统一为 `SnowAcceptedTaskValue`
（`{ accepted = true }`），不改变上面两个输出音量任务的参数和结果契约。
依赖这些任务的组件设置 `minHostVersion: "1.0.8.0"`，并检测对应 feature 或任务的
`system.capabilities(name).hostAvailable`；同版本早期构建也可能尚无这些能力。
每组需要独立申请表中的写权限，已有读取权限和 `audio.output.control` 均不隐含新权限。

| 任务 | 严格参数 | 权限／feature |
| --- | --- | --- |
| `audio.output.selectDevice` | `{ endpointId: string }` | `audio.devices.control`／`task.audio.devices.control` |
| `audio.input.selectDevice` | `{ endpointId: string }` | 同上 |
| `audio.input.setVolume` | `{ volume: number }`，有限值由宿主截断到 0–1 | `audio.input.control`／`task.audio.input.control` |
| `audio.input.setMute` | `{ muted: boolean }` | 同上 |
| `system.display.setBrightness` | `{ monitorId: string, brightness: number }`，有限数值 0–100 | `system.display.control`／`task.system.display.control` |
| `network.wifi.setRadio` | `{ interfaceId: string, enabled: boolean }` | `network.wifi.control`／`task.network.wifi.control` |
| `network.wifi.scan` | `{ interfaceId: string }` | 同上 |
| `network.wifi.connect` | `{ interfaceId, networkId?, profileName?, ssid?, hidden?, security? }`，见下文 | 同上 |
| `network.wifi.disconnect` | `{ interfaceId: string }` | 同上 |
| `network.wifi.forget` | `{ interfaceId: string, profileName: string }` | 同上，另需宿主确认 |
| `bluetooth.setRadio` | `{ radioId: string, enabled: boolean }` | `bluetooth.control`／`task.bluetooth.control` |
| `bluetooth.connect` | `{ deviceId: string }` | 同上 |
| `bluetooth.disconnect` | `{ deviceId: string }` | 同上 |
| `system.power.setPlan` | `{ planId: string }` | `system.power.control`／`task.system.power.control` |
| `system.power.setMode` | `{ mode: "balanced" / "efficiency" / "performance" }` | 同上 |
| `system.power.lock` | 无参数 | `system.power.action`／`task.system.power.action` |
| `system.power.sleep` | 无参数，另需宿主确认 | 同上 |
| `system.power.restart` | 无参数，另需宿主确认 | 同上 |
| `system.power.shutdown` | 无参数，另需宿主确认 | 同上 |

所有 ID 必须是对应读取主题返回的非空字符串。所有十九项，包括主动无线扫描，都要求
当前可信用户手势；定时回调、采样回调和组件自行声称的手势不能提交写操作。参数必须保留
真实 Lua 数字／布尔类型；未知键、字符串代替数字、`password`、`hostConfirmed`、任意 XML
或系统命令都不接受。参数类型／格式错误在 `task.start` 同步抛出 Lua 错误，可用 `pcall`
捕获；已创建任务的异步失败则由 `task.done` 报告。新任务默认每个实例同时一项；
`audio.input.setVolume` 与 `system.display.setBrightness` 允许最多四项待处理请求，
共享服务合并同一实例、同一目标的连续调节，旧任务会收到取消结果。组件仍应限制提交频率，
并以最新任务和真实回读更新界面。原有输出音量任务的并发与参数契约不变。

`network.wifi.connect` 必填 `interfaceId`，且 `networkId`、`profileName`、`ssid` 三者
必须且只能提供一个非空字符串。`ssid` 是至多 32 字节的 UTF-8 字符串；直接指定它时必须
提供 `security = "open" / "wpa2" / "wpa3"`。`hidden` 为可选布尔值。使用 `networkId`
时宿主重新解析真实安全类型，不信任组件声称的安全性。保存的 `profileName` 使用现有凭据；
组件应先订阅 `network.wifi`，取得近期缓存中的 interface／network ID；宿主用该缓存中的
真实 SSID 和安全类型显示提示。缺少缓存或目标已消失时返回 `networkGone`，不能通过组件
自报网络名称绕过校验。
新网络所需密码由宿主对话框收集。开放网络不收集密码，不支持的认证交给系统设置。
密码与确认结果不会进入 Lua、`task.done`、参数、日志或配置。忘记网络与睡眠／重启／关机
还需宿主显示目标和操作并取得确认，组件不能绕过或定制确认内容。

设备控制成功以实际执行和后端回读为依据，调用 `task.start` 返回任务 ID 只表示任务已创建；
最新状态从原有读取主题获取，组件不要立即把请求值当成成功状态。扫描等待 Windows 的
扫描完成通知，结果由后续 `network.wifi` 更新提供。锁屏／睡眠／重启／关机的 `accepted`
仅表示 Windows 接受请求，不能证明电脑已进入目标状态；进程退出后也可能没有完成事件。
真实设备消失、策略拒绝、不支持和读回不匹配会失败。通用失败包括 `permissionDenied`、
`userGestureRequired`、`invalidArguments`、`permissionRevoked`、`canceled`；设备失败可包括
`notPresent`、`unavailable`、`actionUnsupported`、`systemSettingsRequired`、`stateMismatch`
和 `timeout`。宿主无法提供提示时返回 `confirmationUnavailable`，用户关闭或拒绝提示返回
`userCanceled`；任务取消使用 `canceled`。不要解析平台错误数字或把未识别错误当成功。

设备选择只接受相应方向的活动端点，并同时修改 console、multimedia、communications 默认
角色；Windows 策略接口不可用时返回 `actionUnsupported`。麦克风音量／静音作用于执行时
默认 multimedia 输入端点。亮度受显示器 WMI／DDC 支持限制。蓝牙连接／断开仅面向支持的
已配对经典音频设备，必须检查 `canConnect/canDisconnect`，不能据此发起配对或通用 BLE
连接。`setMode` 在系统支持且计划兼容时同时设置 AC／电池模式；没有休眠任务，重启／关机
不会强制关闭其他应用。

取消任务、组件销毁／重载、撤权和宿主关闭会清理未完成操作及确认。确认返回后宿主再次核验
实例和授权，迟到结果不交给新实例。取消或超时不能撤销已经提交的系统动作，也不能保证
强制中断同步驱动调用。预览在调用设备服务和宿主提示之前返回确定性模拟结果，不扫描网络、
更改设备、收集密码或执行电源动作；预览成功不代表硬件验收。

缺少对应 feature 时隐藏写入口；若用户点击设置入口，可在同一次可信手势中检查
`system.openSettings` 的宿主支持和授权，再打开 `audio/display/network/bluetooth/power`
中的对应页面。该降级入口也不可用时只显示读取状态。先发布包含完整契约的宿主，再发布
依赖新任务的官方社区组件，不能只凭版本号或原生控制中心可用来判断 Lua 支持。

`system.openSettings` 要求 `shell.launch` 和当前可信用户手势，只接受宿主固定枚举的
`page`：`notifications/audio/display/network/bluetooth/power/storage/apps/personalization/screenTime`。
除 `screenTime` 外，宿主把枚举映射到微软公开的固定 `ms-settings:` 页面。
`screenTime` 打开 SnowDesktop 自己的屏幕使用时间设置页。Lua 不能传 URI、查询参数或
任意设置页名称：

```lua
local settingsTask = task.start("system.openSettings", {
    page = "audio",
})
```

成功值为 `{ accepted = true }`，表示 Windows 接受打开请求；稳定错误包括
`openRejected`、`permissionDenied`、`userGestureRequired` 和 `canceled`。预览只返回
确定性成功结果，不启动 Windows 设置。

剪贴板任务都要求当前可信用户手势，并按读取与修改分别检查 `clipboard.read` 和
`clipboard.write`。每次读写指定一个 `format`，写入替换系统剪贴板当前内容。
`clipboard.clear` 清空当前内容。

| `format` | `clipboard.read` 的 `event.value` 字段 | `clipboard.write` 参数字段 | Feature |
| --- | --- | --- | --- |
| `text` | `text` | `text` | `task.clipboard.text` |
| `html` | `html` | `html` | 读写均用 `task.clipboard.html` |
| `image` | `image`、`width`、`height` | `image` | 读 `task.clipboard.image`，写 `task.clipboard.image.write` |
| `file-reference` | `items` | `items` | 读 `task.clipboard.fileReference`，写 `task.clipboard.fileReference.write` |

读取成功时 `event.value.format` 为请求的格式，写入或清空成功时 `event.value` 为
`{ accepted = true }`。对可选格式用 `widget.hasFeature` 探测当前构建。依赖新格式的组件
需等支持该 capability 的宿主发布后再分发。必需能力写入 manifest 的 `requiredFeatures`，
`minHostVersion` 可设为首个支持该能力的发布版本，仍以 feature 区分同版本的早期构建。

```lua
-- 在用户点击“复制”时运行。旧版宿主可复制纯文本。
local taskId, err
if widget.hasFeature("task.clipboard.html") then
    taskId, err = task.start("clipboard.write", {
        format = "html", html = "<strong>SnowDesktop</strong>",
    })
else
    taskId, err = task.start("clipboard.write", {
        format = "text", text = "SnowDesktop",
    })
end
```

`text` 和 `html` 均接受最多 262144 字节的有效 UTF-8，字符串内禁止 NUL。`html`
读取 Windows `HTML Format` 中的片段，写入时由宿主生成剪贴板头，不附带纯文本表示。
宿主将 HTML 作为字符串传递。

图片读取支持 PNG 和 Windows 位图。支持 `clipboard.image.originalSize` 的宿主按原图尺寸解码，
可处理 Windows 图像接口和当前内存能够承载的图片。较早宿主输出最长边 512 像素。
返回临时 `SnowImageResource`。该句柄可用于
`draw.image` 或 `view.image.source`，在热重载、实例卸载或资源回收后失效。写入接受当前实例
仍可用的图片句柄或 `resource.image` 返回的包内资源，包内图片按比例缩放至每边不超过 2048 像素。
宿主以带 alpha 通道的 `CF_DIBV5` 发布图片。

文件引用读取一次最多返回 32 项，每项为 `{ ref, name, type }`，其中 `type` 为 `file`
或 `folder`。`ref` 可用于 `draw.icon`、`shell.openItem` 和 `shell.revealItem`。写入的 `items`
为包含 1 至 32 个引用字符串的连续数组，可使用本实例从 `clipboard.read` 获得的当前 `ref`
或可读的 `filesystem` 句柄，分别要求 `clipboard.read` 或 `filesystem.userSelected.read` 权限。
剪贴板文件项采用 Explorer 兼容的 `CF_HDROP` 复制格式。引用隐藏实际路径，文件内容读取继续使用
独立的 `filesystem` 授权。

支持 `clipboard.filePaths` 时，用 `task.start("clipboard.write", { format = "file-paths", items = refs })`
把 1 至 32 项完整地址写为 `CF_UNICODETEXT`，每行一个地址。接受当前实例手动读取的
`items[i].ref` 或订阅事件的 `pathRefs`。操作需要可信用户手势及 `clipboard.read` 和
`clipboard.write` 授权。引用仅在当前实例内有效，并随宿主回收而过期。

任务在后台访问 Win32 剪贴板，同一实例最短间隔 100 ms。可能返回的错误包括
`rateLimited`、`clipboardBusy`、`formatUnavailable`、`clipboardTooLarge`、
`clipboardReadFailed`、`clipboardWriteFailed`、`clipboardImageDecodeFailed`、
`clipboardImageDimensionsInvalid`、`clipboardImageUnavailable`、`clipboardReferenceUnavailable`、
`invalidReference`、`handleAccessDenied`、`permissionRevoked` 和 `canceled`。预览从固定样例读取，
写入和清空返回模拟结果，系统剪贴板保持原样。

#### 剪贴板变更订阅

`data.subscribe("clipboard.changes")` 使用 `data.clipboard.changes` feature，
要求用户独立授权 `clipboard.observe`。组件在 `setup` 创建订阅，在 `data.change`
事件中检查 `event.topic == "clipboard.changes"` 并读取 `event.clipboard`。
事件同时提供 `subscriptionId` 与单调递增的 `revision`。

| `event.clipboard.format` | 字段 |
| --- | --- |
| `text` | `text`，最多 262144 字节的 UTF-8 |
| `image` | `rgb`，按行排列的 RGB 二进制字符串，以及 `width`、`height`，最长边 32 像素。支持 `data.clipboard.changes.image` 时可额外返回图片资源 |
| `file-names` | `names`，最多 32 个文件或文件夹展示名。支持 `clipboard.filePaths` 且获准 `clipboard.read` 时，可附带按相同顺序排列的 `pathRefs` |
| `empty` | 无历史内容，读取失败时带 `error` |

一次变更优先投递图片，其次是文件展示名，最后是文本。宿主识别
`Clipboard Viewer Ignore`、`ExcludeClipboardContentFromMonitorProcessing`、
`CanIncludeInClipboardHistory=0` 和 `CanUploadToCloudClipboard=0`，命中时投递
`empty`。可信手势中的 `clipboard.read` 仍可获取当前图片句柄和文件引用。

支持 `data.clipboard.changes.image` 的宿主可在图片变更中附带实例绑定的
`image` 句柄及 `imageWidth`、`imageHeight`。支持 `clipboard.image.originalSize` 时保留
原始分辨率。每实例最多保留最近 8 个不同的后台图像资源。剪贴板像素缓存会优先保留最新
资源，可以单独容纳一张超过常规缓存额度的原图。事件仍同时返回独立缩略图。
资源被淘汰、组件重载或卸载后句柄失效，可用
`resource.status(image).state` 检查。用户点击时，可以将仍可用的句柄作为
`task.start("clipboard.write", { format = "image", image = image })` 的参数，
写入需要 `clipboard.write` 授权。较早构建继续投递原有的缩略图字段。

`clipboard.imageIdentity` 让订阅事件和手动读取图片的任务结果同时提供
`imageId`。同一个宿主解码出的图片像素与尺寸相同，ID 就相同。
订阅缺少可写图片句柄时仍提供 ID，组件可用它合并重复记录。该字段为不透明字符串，
仅用于本次会话中判断图片内容是否相同。

订阅从后续变更开始，组件失焦或暂时隐藏时继续运行。该主题由 Windows 通知驱动，
忽略采样间隔与隐藏策略。快速覆盖或队列饱和时，中间变更可能被跳过。
`handle:value()` 提供 `available`、`warmingUp` 和 `error` 状态，内容只随事件投递。
最后一个获准订阅释放时注销监听。退订、撤权、禁用及组件卸载都会停止交付。
预览返回 `previewUnavailable`。

宿主须先发布此 feature，再发布声明 `clipboard.observe` 的组件。使用
`requiredFeatures` 区分同版本的早期宿主构建，API 版本沿用 2。

文件选择器只在当前可信用户手势中启动，并且只把用户实际选择的范围授予当前组件
包与当前实例。`filesystem.pickOpen` 要求 `filesystem.userSelected.read`；
`filesystem.pickSave` 要求 `filesystem.userSelected.write`；`filesystem.pickFolder`
的 `access=read/write/readWrite` 分别要求对应的一项或两项权限：

```lua
local openTask = task.start("filesystem.pickOpen", {
    extensions = { "txt", "md" },
})
local saveTask = task.start("filesystem.pickSave", {
    extensions = { "json" },
    suggestedName = "export.json",
})
local folderTask = task.start("filesystem.pickFolder", {
    access = "readWrite",
})

-- 成功：event.value = {
--   handle = "filesystem:...", kind = "file"|"folder",
--   access = "read"|"write"|"readWrite", name = "仅用于显示的名称"
-- }
```

`extensions` 最多 16 项，只接受无通配符的安全扩展名；`suggestedName` 只能是文件名，
不能传路径。句柄使用系统随机 token，保存于 Lua 普通存储之外的宿主注册表，并同时
绑定 package ID 与实例 ID；组件删除或软件包卸载时撤销。Lua 永远得不到绝对路径，
其他实例也不能解析或撤销该句柄。稳定错误包括 `permissionDenied`、
`userGestureRequired`、`userCanceled`、`pickerUnavailable`、`pickerFailed`、
`invalidSelection`、`handleQuotaExceeded`、`handlePersistenceFailed` 和 `canceled`。
预览返回固定虚拟句柄且不打开系统对话框。

`task.filesystem.access` 在同一句柄边界上公开 `stat/list/read/write/release`：

```lua
local statTask = task.start("filesystem.stat", { handle = selectedHandle })
local listTask = task.start("filesystem.list", {
    handle = selectedFolder,
    offset = 0,
    limit = 50,
})
local readTask = task.start("filesystem.read", {
    handle = selectedFile,
    encoding = "utf8",
    maxBytes = 512 * 1024,
})
local writeTask = task.start("filesystem.write", {
    handle = selectedFile,
    encoding = "utf8",
    text = nextText,
    expectedRevision = previouslyReadRevision,
})
local binaryReadTask = task.start("filesystem.read", {
    handle = selectedFile,
    encoding = "binary",
    maxBytes = 1024 * 1024,
})
local binaryWriteTask = task.start("filesystem.write", {
    handle = selectedFile,
    encoding = "binary",
    data = byteString,
    expectedRevision = previouslyReadRevision,
})
local releaseTask = task.start("filesystem.release", {
    handle = selectedHandle,
})
```

`stat`、`list`、`read` 要求 `filesystem.userSelected.read` 和可读句柄；`write` 要求
`filesystem.userSelected.write` 和可写句柄。`release` 只撤销当前实例自己的句柄，不要求
额外权限或手势；句柄仍有任务执行时返回 `handleBusy`。`stat` 返回
`{ handle,kind,name,size?,modifiedMs,readOnly,revision }`；`list` 只枚举一层，分页范围
0–10000、每页 1–100，并把非 reparse 子项转换为同一实例的新 opaque handle；超过
10000 个可枚举子项返回 `directoryTooLarge`。`read`/`write` 默认使用 `encoding=utf8`；
UTF-8 读取返回 `text`，NUL 或非法编码返回 `invalidEncoding`。UTF-8 写入允许 `text=""`，
表示将文件内容清空；省略 `text` 仍是无效请求。探测到
`task.filesystem.binary` 后可显式使用 `encoding=binary`，读取结果改为 `data`，写入也必须
传 `data`；Lua 字符串中的 NUL 和非 UTF-8 字节会被原样保留。两种模式的调用方上限与宿主
硬上限都不超过 1 MiB，整文件读写不会因此开放路径或扩展句柄范围。

新增的 `task.filesystem.picker.multiple` 支持对 `pickOpen`、`pickFolder` 传入
`multiple=true`，每次最多选择 128 项。结果增加 `items` 数组，原来的
`handle/kind/access/name` 仍表示第一项；`pickSave` 不接受 `multiple`。
取消不会改变已有选择；一次授权失败时回收本次新创建的句柄，保留既有句柄。

新增的 `task.filesystem.list.names` 支持 `filesystem.list` 的 `grantHandles=false`。
此模式只返回子项元数据，不创建永久子句柄，`items[*].handle` 缺省；其他分页、排序、
目录边界保持原样。适用于大量图片目录；组件只需保存文件夹句柄及子项名称。

新增任务 `filesystem.image`（feature `task.filesystem.image`，权限
`filesystem.userSelected.read`）在工作线程解码所选文件：

```lua
task.start("filesystem.image", { handle = selectedFile, maxDimension = 2048 })
task.start("filesystem.image", { handle = selectedFolder, name = "photo.jpg" })
```

`name` 仅允许一个直接子文件名；传入时句柄必须为文件夹，省略时必须为文件。
拒绝路径穿越、分隔符、NTFS 备用数据流及 reparse point。解码过程中固定目录和文件句柄，
防止路径替换。结果含 `image/width/height` 及文件元数据；其中 `handle` 仍是传入的授权
句柄，文件夹子图片再次加载须继续提供 `name`。`image` 是当前实例的临时资源句柄，可用于
`draw.image`、`draw.imageFit`、`view.image`，不得写入 storage。
最长边默认及最大 2048，可指定 1–2048，保持比例且不放大小图。文件上限 64 MiB、源图最多
32768×32768 且总像素不超过 64 Mi；WIC 支持的格式按首帧解码，并应用 EXIF 方向。
默认只读取 GIF/TIFF 首帧。具备 `task.filesystem.image.gif` 时，传入 `animateGif=true`
可让多帧 GIF 返回按行排列的合成帧图集。此时 `width/height` 为图集尺寸，`maxDimension`
限制单帧最长边。按 `frameWidth/frameHeight` 用 `draw.imageRegion` 取帧，按
`frameDelays` 数组（毫秒，低于 20 ms 按 100 ms）自行控制播放与循环。
图集最大 2048×2048，必要时缩小帧。超过 512 帧、画布超过 8 Mi 像素或累计超过
256 Mi 像素时回退首帧，静态结果无上述三个帧字段；WebP 等格式取决于系统解码器。损坏或不支持的文件返回
`imageDecodeFailed`，超尺寸返回 `imageDimensionsInvalid`，打开失败为 `imageOpenFailed`。
任务受取消、实例销毁、权限撤回和来源句柄约束；禁止跨实例使用图片资源。
共享运行时图片的 CPU 像素缓存上限 64 MiB，GPU 位图随资源一起淘汰，原有实例/全局数量
限制继续有效。资源被淘汰后 `resource.status(image).state` 为 `error`，组件应重新加载。

以上能力属于 API v2 的增量扩展，不提高 `apiVersion`。依赖它们的组件必须声明相应
`requiredFeatures`，不能只判断 `minHostVersion=1.0.6.0`：同版本早期构建也可能缺少能力。
官方相册组件应在具备以上 feature 的宿主发布后发布；旧宿主不执行不兼容组件。

`write` 是 1 MiB 内的原子整文件替换，同一实例最短间隔 100 ms；传入
`expectedRevision` 时，文件不存在或 revision 已变化均返回 `conflict`。成功返回新的
`{ accepted,size,modifiedMs,revision }`。其他稳定错误包括 `invalidReference`、
`handleAccessDenied`、`notFile`、`notFolder`、`notFound`、`accessDenied`、
`reparsePointDenied`、`fileTooLarge`、`fileChanged`、`readFailed`、`writeFailed`、
`rateLimited`、`permissionRevoked` 和 `canceled`。这些任务不接受路径，也不递归遍历；
目录监听使用独立权限 `filesystem.userSelected.watch`，只接受
`filesystem.pickFolder` 返回且仍属于当前包、当前实例的 folder handle：

```lua
local changes = data.subscribe("filesystem.watch", {
    handle = selectedFolder,
    whenHidden = "pause",
})

local snapshot = changes:value()
if snapshot.available then
    for _, change in ipairs(snapshot.value.events) do
        -- kind: added / removed / modified / renamed
        -- name/oldName 仅用于显示；仍存在的子项可能带 opaque handle
    end
    if snapshot.value.overflow then
        task.start("filesystem.list", { handle = selectedFolder })
    end
end
```

监听只覆盖所选目录的一层，不递归、不跟随 reparse point，也不返回绝对路径。宿主通过
`ReadDirectoryChangesW` 按 subscription 隔离监听，并把连续通知合并到最多 256 个事件；
内核缓冲溢出时返回 `overflow=true`，调用方必须重新 `filesystem.list`，不能把事件列表
当作完整目录状态。隐藏策略固定收敛为 pause；隐藏、退订、卸载、撤权与关闭都会立即取消
监听并清空待发事件。`data.change` 会带 `topic="filesystem.watch"`、`subscriptionId`、
`revision` 和 `overflow`，同一组件监听多个目录时应按 subscription ID 区分。
事件中的子项授权还会核对生成事件时的目录身份；目录被替换、移动或改为链接后，旧事件
不能取得替代目录的子项权限。收到失效结果时应重新选择目录并建立订阅。

`filesystem.release` 在对应目录仍被订阅时返回 `handleBusy`。稳定监听错误包括
`invalidReference`、`notFolder`、`permissionDenied`、`invalidDirectory`、
`watchOpenFailed`、`watchStartFailed`、`watchReadFailed` 和 `watchRestartFailed`。
feature 为 `data.filesystem.watch`。

`app.search` 要求 `app.discovery`，不要求用户手势；参数是严格的普通表：`query`
为 1–256 字节有效 UTF-8，`limit` 默认为 50、范围 1–100，`offset` 默认为 0、范围
0–10000。结果按宿主名称/拼音匹配排序并分页，只返回展示字段和实例作用域的不透明
`ref`：

```lua
local searchId, err = task.start("app.search", {
    query = "music",
    limit = 20,
    offset = 0,
})

-- 对应 task.complete 成功值：
-- event.value.items[i] = { ref, title, source, type }
-- event.value.nextOffset / hasMore / catalogRevision
```

如果应用索引仍在构建，完成事件返回 `appIndexNotReady`；可订阅
`app.indexStatus`，在 revision/state 变化后重试。目录在 UI 线程复制成不可变快照，
实际匹配在独立任务线程完成，因此不会让 Lua 或 worker 直接读取桌面应用容器。

`app.launch` 要求独立的 `app.launch` 权限和当前可信用户手势，只接受同一组件实例
先前搜索得到的 `ref`：

```lua
-- 必须位于直接 click/action 回调的同步调用栈：
local launchId, err = task.start("app.launch", { ref = item.ref })
```

Lua 不会取得可执行文件路径、参数、Shell verb 或工作目录，也不能伪造其他实例的
引用。应用目录 revision 改变后旧引用返回 `staleReference`；未知、被回收或跨实例
引用返回 `invalidReference`。成功值与媒体动作一样为 `accepted=true`，只表示宿主的
Shell 启动队列已接受请求，不代表目标进程最终成功启动。

`desktop.search` 与 `everything.search` 提供有界、可取消的项目搜索。两者都接受
`query/limit/offset` 严格参数；query 为 1–256 字节有效 UTF-8，limit 范围 1–100，
offset 范围 0–100。`desktop.search` 要求 `desktop.read`：宿主最多复制 2048 个当前
桌面项目为不可变快照，实际名称/拼音匹配在任务线程完成。`everything.search` 要求
`everything.search` 权限，每实例最多一个并发任务，在后台调用本机 Everything
索引；宿主把进程级 Everything SDK 调用串行化，避免与 SnowDesktop 自身搜索互相覆盖。

```lua
local desktopTask = task.start("desktop.search", {
    query = "report", limit = 50, offset = 0,
})
local everythingTask = task.start("everything.search", {
    query = "report", limit = 50, offset = 0,
})

-- 两者的 task.complete 成功值结构相同：
-- event.value.items[i] = { ref, title, source, type }
-- event.value.nextOffset / hasMore / revision
```

结果只含展示字段和当前组件实例可用的不透明 `ref`，不含文件系统路径。组件可将该
ref 直接传给 `draw.icon(ref, ...)`；不得持久化、解析或自行构造。桌面 revision 变化
后旧桌面引用返回 `staleReference`；未知、已回收或跨实例引用返回
`invalidReference`。取消 Everything 搜索会抑制结果投递，但不能保证中断已经进入
Everything IPC 的一次查询。

项目打开、定位和桌面刷新要求 `desktop.action`，并且只能在直接指针动作或菜单命令
的可信手势调用栈中启动。`shell.openItem/revealItem` 只接受同一实例先前由
`desktop.search/everything.search` 返回的 ref；`desktop.refresh` 不接受参数：

```lua
local openTask = task.start("shell.openItem", { ref = item.ref })
local revealTask = task.start("shell.revealItem", { ref = item.ref })
local refreshTask = task.start("desktop.refresh")
```

成功值为 `{ accepted = true }`。稳定错误包括 `invalidReference`、`staleReference`、
`openRejected`、`revealRejected`、`permissionDenied`、`userGestureRequired` 和
`canceled`。应用 ref 仍只能交给 `app.launch`，项目 ref 不能交给 `app.launch`。

通知任务要求 `notification.post` 权限，但不要求用户手势。`notification.show` 接受
`title/message`，并可选接受包内 `resource.image` 句柄、0–1 的 `progress` 和最多两个
`{ id, label }` 操作按钮；标题为 1–256 字节、正文为 1–2048 字节的有效 UTF-8，均不得包含
NUL。其 `task.complete.value.notificationId` 是宿主生成、仅当前组件实例可用的不透明
ID：

```lua
local taskId, err = task.start("notification.show", {
    title = l10n.tr("widget.name"),
    message = l10n.tr("widget.completed"),
    image = resource.image("completed"),
    progress = 1,
    actions = {
        { id = "open", label = l10n.tr("widget.open") },
    },
})
```

拿到 ID 后可用 `notification.update` 替换任一内容字段；`image=false`、
`progress=false` 和空 `actions` 数组分别清除图片、进度和按钮。用
`notification.dismiss` 关闭已投递通知。`notification.schedule` 在 `atMs` 指定的未来
Unix 毫秒时间由宿主按需唤醒投递，无需 Lua 轮询；时间最多可提前 366 天，成功同样返回
`notificationId`。尚未投递的 ID 可更新或用 `notification.cancel` 取消；已投递 ID 应使用
`dismiss`。预约投递后会收到 `event.kind == "notification.delivered"`，其中包含
`notificationId/ok/error`。按钮激活会向创建通知且仍存活的实例投递
`event.kind == "notification.action"`，携带 `notificationId/actionId`，该回调处于可信用户
手势作用域；实例已经卸载或热重载时安全丢弃：

```lua
local scheduledTask = task.start("notification.schedule", {
    title = "休息时间",
    message = "起来活动一下",
    atMs = time.now() + 5 * 60 * 1000,
})

task.start("notification.update", {
    notificationId = savedNotificationId,
    message = "延长两分钟",
})
task.start("notification.cancel", {
    notificationId = savedNotificationId,
})
```

宿主限制每实例每分钟实际投递最多 5 次、每实例最多保留 64 个 ID（其中预约最多
32 个）；已投递 ID 保留 24 小时。预约以原子文件绑定组件实例 ID、包 ID 和不透明通知
ID，应用重启后会绑定新的 Lua VM generation，错过不超过 24 小时的到期时间会在组件
恢复后补投；组件卸载、禁用、热重载或权限撤销会删除其预约，不让旧包代码继续后台
通知。预约文件保存资源名而不是绝对路径，并持久化进度和按钮；恢复时重新在当前包根解析
图片。预览异步返回确定性 ID，但不会写入预约文件或产生系统通知。
除通用的 `permissionRevoked` 和 `canceled` 外，稳定错误包括 `invalidArguments`、
`notFound`、`invalidState`、`quotaExceeded`、`providerUnavailable`、
`persistenceFailed` 和
`notificationFailed`。组件应把权限放在 `optionalPermissions`，拒绝通知时仍完成自身
主功能。纯文本通知使用系统托盘；带图片、进度或按钮的通知使用不抢占桌面焦点的宿主通知
窗。运行时图片句柄不能作为通知图片，操作按钮最多两个且 ID 在单条通知内必须唯一。
不得使用已移除的 `system.notify` 绕过任务与权限模型。

`calendar.create`、`calendar.update`、`calendar.remove` 要求 `calendar.write`，参数只接受严格字段。
create/update 共用 `title/date/allDay/startMinutes/endMinutes/notes/reminderMinutes`；
update 另需宿主事件 `id` 和正整数 `expectedRevision`，remove 只接受 `id`。提醒值
限定为 `-1/0/5/15/30/60/1440`，日期必须是有效 `YYYY-MM-DD`，文本和时间范围在
进入日历服务前完成边界检查。宿主对 ICS 订阅日程的更新和删除返回 `read_only`。
新增和更新不要求手势；删除必须从直接指针动作或菜单命令的可信调用栈启动。

`calendar.feishu` 标记远程日程支持。用户在设置的「飞书日历」连接账号并勾选日历后，
`calendar.feishuCalendars()` 使用 `calendar.read` 返回这些日历的 `id`、`name`、`writable`。
`calendar.events` 数据中的飞书事件包含 `calendarId` 和 `writable`。新增飞书日程时，
`calendar.create` 可指定一个已勾选且可写的 `calendarId`。更新和删除沿用已有事件 ID，
由宿主定位飞书原日历。写入仍要求 `calendar.write`，删除仍要求可信手势。
飞书 / Lark 请求在后台执行。宿主读取日程时可排队一笔写入，读取结束后执行并返回任务结果。
已有写入排队或执行时，其他写入仍可能返回 `remoteBusy`。
可将 `reminderMinutes` 传给创建任务写入云端提醒。
编辑仅存在于云端的日程时，传入 `setReminder = true` 更新提醒值，省略时保留云端提醒。
组件使用宿主连接的账号，无需单独申请飞书或 Lark 权限，宿主凭据不会传给组件。

`calendar.feishu.binding` 启用本地日程上传绑定。检测能力后，组件可以在
`calendar.create` 或 `calendar.series.create` 传入 `calendarId` 和 `bindLocal = true`。
要上传已存在的单次日程，或未修改过单次实例的系列，同时传入 `sourceId` 和
`sourceRevision`。云端写入成功后，宿主保存本地日程和关联，并返回本地 ID。绑定
日程的数据包含 `boundCalendarId`，同一日程在宿主查询结果中只出现一次。
更新或删除绑定日程用原有日程 ID 和任务名。云端操作成功后才更新或删除本地记录。
多选日期逐日写入。部分云端写入成功会返回 `remotePartial`，可用相同设置重试。
整个多选日期系列可编辑共同字段，日期可逐条修改。周循环、月循环由云端重复规则表示。
`calendar.feishuCalendars()` 的 `provider` 字段为 `feishu` 或 `lark`，
可与 `name` 一起显示。旧宿主缺少绑定能力时，组件可继续提供本地日程。

`calendar.feishu.linkLocal` 启用从云端绑定到本地。组件对 `calendar.events` 中
`canLinkLocal = true` 的日程调用 `calendar.linkLocal`，参数为 `id` 和
`expectedRevision`，需要 `calendar.write`。宿主保留原云端 ID，返回新建或已有的
本地条目。可绑定的范围包括可编辑的单日事件和单日重复实例。
刷新时会把云端的标题、备注、日期、时间和可支持的提醒更新到对应的本地单次日程。

系列任务为 `calendar.series.create`、`calendar.series.update`、
`calendar.series.remove`，要求 `calendar.write` 和
`task.calendar.series` capability。create/update 使用上述事件字段，另需平铺的
`kind`（`dates`、`weekly`、`monthly`）、`dates`（ISO 数组）、`startDate`、
`endDate`（空字符串表示永不结束）、`interval`（1–99）、`weekdays`（1=周日，
1–7 数组）和 `monthDay`（0 表示月末，或 1–31）；`date` 为开始日期。
dates 模式接收 1–366 个去重日期；weekly/monthly 以开始日期所在周/月为间隔起点，
起止日期均包含当日，短月份没有指定日期时跳过。update/remove 另需系列 `id`
和正整数 `expectedRevision`，remove 需要可信手势。`calendar.seriesById(id)`
需要 `calendar.read` 和 `calendar.series` capability，返回系列规则、修订号及
以原定日期为身份的单次改动；找不到时返回 nil。`calendar.events` 中系列实例增加
`seriesId`、`occurrenceDate`、`occurrenceOverride`。现有 `calendar.update/remove`
继续作用于一个实例。修改整个系列会保留仍匹配新规则的单次改动，移除不再匹配的改动。
调用方应在规则变化导致改动丢失前向用户确认。API 仍为 v2；旧宿主缺少上述 capability
时，组件应保持原有单日编辑界面。官方组件应在支持这些 capability 的宿主发布后发布。

```lua
local updateId, err = task.start("calendar.update", {
    id = item.id,
    expectedRevision = item.revision,
    title = item.title,
    date = item.date,
    allDay = item.allDay,
    startMinutes = item.startMinutes,
    endMinutes = item.endMinutes,
    notes = item.notes or "",
    reminderMinutes = item.reminderMinutes,
})
```

成功结果为 `{ id, revision }`；删除的 revision 为 0。更新冲突返回
`error="conflict"`，并在完成事件的 `currentRevision` 给出宿主当前 revision。
其他稳定错误包括 `not_found`、`title_required`、`text_too_long`、`invalid_date`、
`invalid_time`、`invalid_reminder`、`event_limit`、`save_failed`、
`permissionDenied`、`userGestureRequired` 和 `previewReadOnly`。

`location.current`（可选 capability `task.location.current`）要求用户授予 `location.read`，
并且从直接指针、键盘或菜单动作的可信手势调用。宿主必须处于前台，Windows 系统位置服务和
应用位置权限必须允许访问。它在 UI 线程调用 Windows `Geolocator.RequestAccessAsync`，获准后
异步读取位置，不调用第三方 IP 定位服务。每个实例最多一个在途请求。

```lua
if widget.hasFeature("task.location.current") and widget.hasPermission("location.read") then
    local id, err = task.start("location.current", { timeoutMs = 15000, maximumAgeMs = 300000 })
end
```

两个参数都必须为整数：`timeoutMs` 为 1000–30000，默认 10000；`maximumAgeMs` 为
0–3600000，默认 300000。位置读取的超时不包含 Windows 用户授权对话框的等待时间。
完成事件的成功 `value` 为 `{ latitude, longitude, accuracyMeters, timestampMs, source }`；
时间戳为 UTC Unix 毫秒，精度为米。`source` 为 `satellite/wifi/cellular/ip/default/obfuscated/unknown`。
Windows 自身可能返回 IP 或默认位置；组件不能把这些来源写成精确 GPS，应显示来源和精度，
并提供城市选择。位置不会自动写入宿主持久化存储；组件只应保存其功能所需的数据。

错误包括 `permissionDenied`、`userGestureRequired`、`foregroundRequired`、`locationDenied`、
`locationUnavailable`、`locationTimeout`、`permissionRevoked` 和 `canceled`。
预览返回 `previewUnavailable`，不会访问系统定位或弹出授权。取消、权限撤销和实例销毁
会取消 Windows 异步操作，迟到的结果不再交付到组件。API 仍为 v2 的增量扩展；依赖该功能
的官方社区组件应在支持该 capability 的宿主发布后发布。新宿主上的权限拒绝或定位不可用
可降级到城市选择。旧宿主和同版本早期构建的清单校验器不认识 `location.read`，即使它
声明为可选权限也会拒绝加载；依赖此权限的组件必须声明 `task.location.current` 为
required feature，不能承诺这些构建能够加载。低于组件 `minHostVersion` 的宿主也会拒绝加载。

声明并探测 `task.game.artwork` 后，可调用 `task.start("game.artwork", options)` 异步读取指定的 Steam 或 Epic 游戏封面。请求需 `network.internet`，通过宿主已有的本地封面缓存和对应平台获取图片。

| 参数 | 取值 |
| --- | --- |
| `provider` | `"steam"` 或 `"epic"` |
| `gameId` | Steam App ID 可传正整数或十进制字符串。Epic 使用小写 `namespace.catalogItemId` 或旧版 AppName。 |
| `format` | `"portrait"` 或 `"landscape"`，默认 `"portrait"`。 |
| `maxDimension` | 最长输出边 64–1024 像素，默认 768。保持源图比例。 |

也可声明并探测 `task.game.artwork.fromItem`，以 `ref` 代替 `provider` 和 `gameId`。例如，`task.start("game.artwork", {ref=item.reference,format="landscape"})`。支持同一实例从原生集合、桌面搜索、Everything 搜索、应用搜索、宿主绑定槽和有授权的剪贴板文件引用取得的有效项目。宿主在排队时复核来源授权与引用，不向 Lua 返回路径、启动参数或 URI。

支持 Steam/Epic 游戏启动 URI、包含该 URI 的本地 `.url` 文件，以及保存相应启动目标的本地 `.lnk`。Steam 的 `steam.exe -applaunch <App ID>` 和 Epic 启动器的游戏 URI 参数也可识别。普通程序、网络位置的快捷方式和无法识别的平台目标返回 `artworkUnavailable`；失效引用返回 `invalidReference`。同时传入 `ref` 与显式游戏参数会被拒绝。两种入口都要求 `network.internet`。无该能力的旧宿主可继续按显式 ID 请求或使用本地选择的封面与通用模板。

`task.complete` 成功时返回 `value.image`、`value.width`、`value.height` 和 `value.source`。用 `draw.imageFit` 或 `view.image` 绘制临时 `image` 句柄。保存游戏 ID 以便后续重新请求，按可见内容加载封面并遵守运行时图片配额。无图时返回 `artworkUnavailable`，预览返回 `previewUnavailable`。缺少特性的旧宿主可使用组件已有图标作为回退。

声明并探测 `task.game.artwork.steamGridDb` 后，`game.artwork` 支持 `provider="steamgriddb"` 和 `asset`。`asset` 使用 SteamGridDB CDN 返回的相对路径，如 `grid/<32 位小写十六进制>.png` 或 `thumb/<32 位小写十六进制>.jpg`，也支持 JPEG 和 WebP。宿主从 `cdn2.steamgriddb.com` 获取、缓存和解码图片。选择图片时可保存 `asset`，重新加载时调用同一任务；Lua 图片句柄随实例 VM 生命周期失效。此入口使用 `network.internet`，与 `ref` 或 `gameId` 互斥，`format` 不改变所选原图。搜索游戏和枚举封面可通过 `network.request` 使用用户自己的 SteamGridDB 密钥。此增量保持 API v2，缺少特性的宿主继续使用已有封面入口。

`network.request` 要求 `network.internet`，支持 HTTP/HTTPS 的 `GET/HEAD/POST/PUT/PATCH/DELETE`、
有界自定义请求头和请求体，但仍不启用 WinHTTP Cookie 或系统认证。默认可访问公网、本机和局域网服务，
使用 Windows 系统及当前用户的代理设置，兼容 TUN 虚拟地址，不按 DNS 或连接 IP 的公网属性拦截。
HTTPS 仍使用系统 TLS 证书校验。如果组件功能固定依赖少数服务，
可以在 `networkDomains` 中逐项声明精确主机名，主动把自身网络范围收窄。域名限制不支持
通配符或子域继承，可使用 `nas.local` 等本地域名。`networkDomains` 清单仍只接受带点的 DNS 名称；
直接请求 `localhost` 或 IP 地址时应省略此字段。URL 不接受内嵌用户名/密码。
该行为通过 `task.network.standardHttp` 标记；旧宿主及同版本早期构建缺少该标记时仍可能只支持公网
HTTPS 且不使用系统代理。组件依赖 HTTP、本地服务或代理时应声明该 required feature，或用
`widget.hasFeature("task.network.standardHttp")` 检测后提供兼容提示；仅比较 `minHostVersion` 不足以区分同版本构建。
无需提升 `apiVersion`；现有公网 HTTPS 调用参数和返回值不变。每实例该任务最多并发 2 个，参数只接受：

- `url`：1–2048 字节有效 UTF-8 HTTP/HTTPS URL；清单声明了 `networkDomains` 时主机必须精确命中；
- `method`：上述六个大写方法，默认 `GET`；
- `headers`：最多 32 个 RFC token 名称；普通值必须是单行 UTF-8，也可以使用下述 secret descriptor；注入后合计不超过 32 KiB；
- `body`：普通字符串字节或一个 secret descriptor，注入后不超过 64 KiB；
- `timeoutMs`：1000–30000，默认 15000；
- `cacheSeconds`：0–86400，默认 0，缓存按实例、请求与响应上限隔离；
- `maxBytes`：4096–4194304，默认 524288。大于 1048576 的上限对应
  `task.network.largeResponse`；组件须探测该 feature，旧宿主和同版本早期构建缺少时
  将请求上限保持在 1048576 以内，或将该 feature 声明为 required。现有调用的默认值、
  调用方较小上限及 `responseTooLarge` 行为不变，无需提升 `apiVersion`。组件仍须在
  16 MiB Lua 内存和执行配额内处理响应，避免保存不需要的全文内容。官方社区组件应先
  发布支持该 feature 的宿主，再发布使用更大上限的组件。
- `retryDirect`：布尔值，默认 `false`；仅允许无请求体的 GET/HEAD。设为 `true` 时，首次按
  Windows 代理设置请求；传输失败（含响应读取失败）或收到 HTTP 4xx/5xx 后，最多以无代理
  WinHTTP 会话从原始 URL 重试一次。仍执行 TLS 证书校验、每跳域名/同源约束和响应大小限制；
  取消、重定向被拒绝或响应超限不会触发重试。`timeoutMs` 应用于每次尝试，因此开启后可能
  延长总等待时间。此选项绕过系统 HTTP 代理，不能绕过 TUN/VPN 路由；仅在用户接受直连时启用。
  对应 feature 为 `task.network.retryDirect`。旧宿主拒绝未知参数；组件须探测该 feature，缺少时
  省略 `retryDirect` 并沿用原请求方式，或将该 feature 声明为 required。无需提升 `apiVersion`。
  官方社区组件应先发布支持该 feature 的宿主，再发布使用此选项的组件；同版本早期构建按
  feature 探测降级。

```lua
local requestId, err = task.start("network.request", {
    url = "https://www.example.com/feed.xml",
    timeoutMs = 15000,
    cacheSeconds = 120,
    maxBytes = 512 * 1024,
})

-- 成功：event.value = { status, body, fromCache }
-- HTTP 响应失败时：event.error == "httpStatus"，event.status 可用
```

声明式 `password` 设置取得的引用只能作为 `{ secretRef=ref, prefix=?, suffix=? }` descriptor
交给请求头值或整个 body。任务代理队列只保存引用和公开前后缀；宿主在真正发送前按包和实例
解析并注入正文，完成事件、日志和诊断不会回传正文。例如：

```lua
local tokenRef = storage.get("apiToken")
local requestId, err = task.start("network.request", {
    url = "https://api.example.com/items",
    method = "POST",
    headers = {
        Authorization = { secretRef = tokenRef, prefix = "Bearer " },
        ["Content-Type"] = "application/json",
    },
    body = "{\"limit\":20}",
    maxBytes = 256 * 1024,
})
```

descriptor 的 prefix/suffix 只是原始拼接，不执行 JSON 或 URL 转义；需要结构化编码时应把秘密
放在专用请求头，或确保服务端约定的秘密字符集可直接嵌入。含 secret、非 GET 或非空 body 的
请求强制关闭响应缓存。引用缺失、已清除、来自其他实例或无法由当前 Windows 用户解密时返回
`secretUnavailable`。对应 feature 为 `task.network.headers`、`task.network.requestBody` 和
`task.network.secretReference`。

重定向的每一跳都重新检查 HTTP/HTTPS URL 和可选的精确主机范围；含 secret 的请求仍只允许同源重定向。响应在
worker 中读取，超限立即失败，不会把慢网络 I/O 放进 UI/render 线程。稳定完成错误包括
`requestRejected`、`networkError`、`redirectRejected`、`responseTooLarge`、
`httpStatus`、`permissionRevoked` 和 `canceled`。预览返回确定性的最小 RSS mock，不发起
网络连接。声明了 `networkDomains` 的组件如果请求范围外主机，会得到 `requestRejected`；
RSS、Webhook 阅读器等允许用户填写地址的组件不应声明固定域名范围。

`shell.openUri` 要求 `shell.launch` 和当前可信用户手势，只接受不含用户名/密码的公网
HTTPS URL；`http:`、`file:`、自定义 scheme、localhost、局域网和 IP 内网地址均被拒绝。
成功值为 `{ accepted = true }`，仅表示宿主 Shell 队列接受请求。稳定错误包括
`invalidUrl`、`openRejected`、`permissionDenied`、`userGestureRequired` 和 `canceled`。
阅读器等非核心打开场景应把 `shell.launch` 放入 `optionalPermissions`，无授权时仍显示内容。

六个直接动作 `play/pause/toggle/stop/next/previous` 的参数表可省略，也可只传
`sessionId`。`seek` 需要非负整数 `positionMs`，其含义是相对媒体时间线起点的位置；
`setRate` 需要有限正数 `rate`；`setShuffle` 需要布尔 `shuffle`；`setRepeat` 需要
`mode="none"|"track"|"list"`。所有动作都可选传入 `media.sessions/current` 返回的
不透明 `sessionId`，不传时控制 Windows 当前会话。目标会话已经消失时返回
`notAvailable`；宿主在执行前检查该会话对应的 `can*` 能力，时间线越界返回
`seekOutOfRange`，不支持的控制返回 `actionUnsupported`。会话 ID 仅用于当前快照和
后续短时交互，不应解析或持久化。

启动成功只表示任务进入宿主队列。WinRT 媒体调用在独立工作线程执行；完成后由
`event.kind == "task.complete"` 串行投递，事件包含 `taskId/task/ok`。成功时
`event.value.accepted == true`；失败时 `event.error` 为稳定错误码，例如
`notAvailable`、`actionUnsupported`、`actionRejected`、`mediaActionFailed`、
`permissionRevoked` 或 `canceled`。完成事件不继承原始用户手势，不能借完成回调
连续启动更多高风险动作。

`task.cancel(taskId)` 只接受当前 Lua VM 自己持有的任务。卸载、热重载、撤权和
宿主关闭会自动取消；热重载使用 VM owner token，旧任务结果不会投递给新 VM。
预览不会访问系统媒体会话、音频端点、Windows 设置、真实剪贴板或系统通知，而是异步返回确定性 mock。
媒体参数表只接受上述动作对应字段；其他任务同样拒绝未知字段、错误类型和越界数值。已移除的
`media.playPause/next/previous` 不会注册进 VM，不能绕过任务的手势门禁。

`view.icon` 和 `view.iconButton` 在支持 `view.icon.glyphInk` 的宿主上可以声明
`glyphInkCentered = true`。宿主把字体轮廓的可见边界居中到节点的内容区。
该模式下 `glyph` 使用单个 Unicode 字符。迁移时删除专为字形留白添加的单侧 padding 或偏移。

支持 `view.text.inkAlignment` 的宿主允许 `view.text`、`view.badge`、`view.button`
和 `view.link` 设置 `textInkAligned = true`。宿主用当前文本布局的可见边界执行
`textAlign` 和 `verticalAlign`，水平起止随阅读方向变化。该选项只调整绘制原点，
节点尺寸、换行、截断和命中区域仍由原有布局规则决定。可见范围超过内容区时，该轴按
常规排版处理。未设置此选项的节点继续按行框排版。

### `draw`

即时绘制坐标以组件左上角为 `(0, 0)`：

- `draw.text(x, y, text, size?, color?, maxWidth?, bold?, singleLine?,
  maxHeight?, alpha?, font?, inkAlignment?, style?)`

  声明 `draw.text.layout` 后，文字绘制与测量可共用末尾的 style 表。weight 为 1–999 的字重，覆盖 bold。
  align 和 vertical 分别控制布局框内的水平和垂直对齐，可选 start、center、end。
  lineHeight 指定统一行高，baseline 指定从行顶到基线的距离，默认是行高的 80%。
  digitWidth 指定 ASCII 数字最小前进宽度。距离单位为像素，范围 0–4096，基线不超过行高。
  不传 style 时保留原排版。

  支持 `draw.text.inkAlignment` 时，可在 inkAlignment 参数传入 `{ x = "center", y = "center" }`
  使 `(x, y)` 成为字形可见区域的中心。每轴可取 `"start"`、`"center"` 或 `"end"`，
  横向分别表示左缘、中点和右缘，纵向分别表示上缘、中点和下缘。省略某一轴时，
  该坐标仍表示常规绘制原点。宿主按实际参与绘制的布局计算边界，包含换行与省略号的结果。
  无可见字形时沿用原点。组件可用 `widget.hasFeature("draw.text.inkAlignment")`
  检测支持情况，旧宿主使用原有调用。

- `draw.marqueeText({key, x, y, width, height, text, size?, color?, bold?,
  speed?, gap?, alpha?, font?, inkCentered?}) -> scrolling`

  支持 `draw.text.inkAlignment` 时设置 `inkCentered = true` 可将可见文字在原滚动视区内垂直居中。
- `draw.measureText(text, size?, maxWidth?, bold?, font?, style?)`

  返回原有 `width`、`height` 行框度量。支持 `draw.textInkMetrics` 的宿主在
  渲染时还返回可选 `ink={left,top,width,height}`：相对于同参数 `draw.text`
  原点的可见字形边界，单位与绘制坐标一致。`left`、`top` 可为负，宽高非负；
  空串及纯空白的边界为零，无法测量时省略 `ink`。字体留白使行框中心不一定等于
  字形中心。使用字形大小参与布局计算时读取 `ink`，绘制对齐优先使用
  `draw.text` 的可选字形锚点。像素微调可能带来少量栅格差异。
  此增量不改变调用参数或原有宽高字段；依赖它的组件应声明
  `draw.textInkMetrics`，同版本早期构建也可能缺少该 feature。

- `draw.rect(...)`、`draw.strokeRect(...)`、`draw.line(...)`、`draw.circle(...)`
- `draw.arc(cx, cy, radius, startDegrees, sweepDegrees, thickness?, color?, alpha?)`
- `draw.path(commands, options?)`
  声明 draw.path.strokeStyle 后，options.dash 可选 solid、dash、dot、dashDot、dashDotDot，
  options.cap 可选 flat、square、round、triangle，同时控制两端与虚线段的端点。默认 solid 和 flat。
- `draw.gradientRect(x, y, width, height, startColor?, endColor?, direction?, radius?, alpha?)`
- `draw.gradientRect(x, y, width, height, stops, direction?, radius?, alpha?)`
- `draw.shadow(x, y, width, height, color?, blur?, radius?, offsetX?, offsetY?, alpha?)`
- `draw.sparkline(values, x, y, width, height, color?, thickness?, min?, max?, alpha?)`
- `draw.pushClip(x, y, width, height, options?)`、`draw.popClip()`
- `draw.glyph(glyph, centerX, centerY, size, color?, iconFont?, alpha?) -> boolean`
  使用字体的轮廓边界对齐到指定中心，绘制成功时返回 `true`。支持 `draw.glyph`
  feature，`glyph` 为单个 Unicode 字符，`iconFont` 可为 `"fluent"`（默认）、
  `"fluent-regular"` 或 `"fa"`。旧宿主可用 `draw.fluent` 或 `draw.fa` 降级。
- `draw.image(imageHandle, x, y, width, height, alpha?)`
- `draw.imageFit(imageHandle, x, y, width, height, fit?, alignment?, alpha?, interpolation?, rotationDegrees?, originX?, originY?, cornerRadius?, barSpinSpeed?)`
  声明 `draw.imageFit.barSpin` 后，Dock 与状态栏每个绘制表面可为一张圆形前景图片指定每秒顺时针旋转的度数
  （0–360，0 暂停，省略时按常规图片绘制）。使用正方形、半边长圆角、旋转角 0、中心原点和无额外裁剪。
  图片在静态内容上方绘制。预览和减少动态效果下静止。旧宿主省略末尾参数即可。
- `draw.imageRegion(imageHandle, sourceX, sourceY, sourceWidth, sourceHeight, x, y, width, height, alpha?)`
- `draw.icon(ref, x, y, size?, alpha?, options?)`：要求 `desktop.read`，接受当前实例由
  `app.search`、`desktop.search`、`everything.search` 或 `widget.collectionItems()` 返回且仍有效的不透明引用。
  声明并探测 `draw.icon.desktopAppearance` 后，设置 `options.desktopAppearance=true`，可在已绑定收纳组件的桌面渲染中使用宿主图标美化。宿主模块开启且原生图标可用时应用相应样式。毛玻璃使用组件共享的背景采样，按图标形状和 `alpha` 合成。其他情形回退普通图标绘制。
  已声明并探测可选特性 `draw.icon.sceneBackdrop` 时，先用 `backdropPass="rear"` 绘制要参与取样的后层图标，再用 `backdropPass="sample"` 提交前层玻璃区域，最后以普通 `desktopAppearance=true` 绘制前层图标。`sample` 仅模糊同一次渲染中已提交的后层图标，由前层图标的玻璃形状及透明度限定，玻璃关闭时不出图。缺少特性时用原有单次绘制。
  声明并探测可选特性 `draw.icon.depthBackdrop` 后，在透明区域按从远到近的顺序对每个原生图标调用 `draw.icon(..., {desktopAppearance=true, backdropPass="depth"})`。每次调用先按图标的玻璃形状局部取样已绘制且相互重叠的图标，再把当前图标绘制并纳入后续取样。需要避开取样的装饰应在图标之后绘制。旧版本可继续用 `rear` 和 `sample` 组合。

颜色是 `0xRRGGBB`，透明度单独传入。`draw.image` 在 v2 中接受当前实例的
图片句柄。字体句柄可传给 `draw.text` 和 `draw.measureText`。

`draw.marqueeText` 用于持续横向滚动的单行溢出文字，对应 feature
`draw.marqueeText`。组件必须在 `requiredFeatures` 或 `optionalFeatures` 中声明该
feature。桌面在 `render()` 中调用。Dock 和状态栏分别使用 `draw.marqueeText.dock` 和
`draw.marqueeText.statusBar`，在对应的 `dock.render()` 或 `statusBar.render()` 中调用。
在融合栏的状态栏区域也需要声明状态栏能力。兼容包探测不到相应能力时可绘制静态文字。`key` 必须在一次 render 中
唯一且稳定；同一 key 在数据刷新或重新布局后会尽量保留滚动相位。`width/height` 定义
裁剪视口，文字在视口内纵向居中；文字宽度不超过视口时返回 `false` 并静态绘制，否则
返回 `true`。Dock 和状态栏中超出视口的文字在被截断的一侧渐隐，滚动到首尾时完整可见的一侧保持不透明。
`speed` 的基础值默认每秒 24 个逻辑像素，宿主动画速度倍率按前述规则调整实际
呈现速度，不改写组件命令；`gap` 默认 24。一次 render 最多提交
32 项，文字最多 4096 个 UTF-8 字节。

宿主会把同一次即时 render 中的其他绘制录制为静态命令，后续滚动帧只重放这份缓存、
绘制文字并局部刷新 marquee 视口，不重新进入 Lua，也不产生 `frame` 或 `schedule`
事件。因此持续溢出文字应优先使用此 API，而不是用
`animation.requestFrame`/`schedule.every` 修改偏移。marquee 作为宿主原生覆盖层绘制在
该次即时绘制缓存之上；不要依赖在它之后用其他即时绘制内容遮盖文字。数据、交互、主题
或组件主动失效仍会正常重新执行 render 并更新缓存。组件隐藏时动画暂停；预览、
宿主有效动画偏好关闭或宿主没有动画调度器时从起点静态显示，但返回值仍只表示是否发生溢出。

上述 `arc/path/gradientRect/shadow/sparkline/imageFit` 属于可探测 feature
`draw.advanced`，仅注册到 API v2。它们遵守以下确定性边界：

- `arc` 的 `0°` 指向右侧，正角度顺时针；非零 sweep 最多一圈，宿主会拆成至多
  3 段安全圆弧。
- `path` 接受 1–256 个严格命令，首项必须是
  `{op="move", x, y}`。后续可用 `line`、`cubic`、`quadratic`、`close`；命令表
  拒绝未知字段、元表和稀疏数组。`options` 只接受 `fillColor/strokeColor/thickness/
  alpha/fillRule`，其中 `fillRule` 为 `alternate` 或 `winding`。没有指定填充或描边时
  默认使用白色描边。
- `gradientRect` 绘制线性渐变。方向为 `horizontal`、`vertical`（默认）、
  `diagonalDown` 或 `diagonalUp`，圆角不能超过短边一半。
  探测 `draw.gradientRect.stops` 后，第五个参数可改为 2–32 项的连续数组，
  每项为 `{offset, color}`。色标位置须在 0–1 内严格递增，首尾之外延用最近色标的颜色。
  `alpha` 统一作用于所有色标。旧的两色调用可用作回退。
- `imageFit` 仍只接受当前实例的图片句柄。`fit` 为 `fill/contain/cover/none`，
  `alignment` 为 `start/center/end` 并同时作用于两轴，采样为 `linear/nearest`；
  `cover` 由宿主计算源图裁切，不向 Lua 暴露资源路径或像素。可选旋转角限制为
  `-360–360` 度，正角度顺时针；`originX/originY` 是绘制后图片边界内的归一化支点，
  范围均为 `0–1`，默认以中心 `(0.5, 0.5)` 旋转。探测并声明
  `draw.imageFit.roundedClip` 后，可传入非负 `cornerRadius`；宿主将它裁到目标短边的一半，
  用抗锯齿圆角几何裁切最终图片，省略或传入 0 时保持原有矩形绘制。
  默认 `linear` 与 `draw.image`、`view.image` 使用相同的平滑缩图缓存；`nearest` 不做预滤波。
- `shadow` 的 blur 为 `0–64`，最多产生 16 层宿主受控的柔和衰减；它不是任意
  shader 或无界高斯效果。圆角不能超过短边一半，偏移和扩散后的区域仍受坐标预算约束。
- `sparkline` 接受 1–512 个有限数值。`min/max` 必须成对提供且严格递增；省略时宿主
  自动计算范围，越界样本裁到绘图区。所有宽高、坐标、线宽、颜色和透明度都经过有限值
  与上限检查，不会因一次调用创建无界工作量。

探测 `draw.imageRegion` 后，可将当前实例图片的一部分拉伸到指定目标矩形。源坐标
以可绘制图片左上角的像素 (0, 0) 为原点，四项均为整数，矩形必须完全落在图片内。
包内图片和自建 RGBA 位图使用原始像素尺寸。目标坐标和宽高沿用组件绘制坐标，
使用最近邻采样并保留像素透明度。`alpha` 可在 0–1 内再调整整体透明度，默认 1。
旧宿主可在清单额度内把所需区域另存为透明 PNG，并用 `draw.imageFit` 的 `nearest` 绘制。

### `layout`

`layout.width/height` 保留现有的完整 surface 渲染尺寸，适合需要覆盖整个即时绘制
surface 的兼容代码。探测 `layout.relativeUnits` 后，响应式布局应改用
`layout.contentWidth/contentHeight`；它们与声明式 View Tree 根节点实际收到的内容框
处于同一坐标系，并与 `widget.context().layoutSize` 一致。桌面底栏需要固定占位时，
content height 已扣除该保留区；panel/dialog/popover 则使用各自完整内容框。

`layout.vw(percent)`、`layout.vh(percent)`、`layout.vmin(percent)` 和
`layout.vmax(percent)` 接受 0–100 的有限百分比，分别返回根内容宽、高、短边和长边的
对应比例。圆形、方形和跨宽高比保持一致的控件优先使用 `vmin`；横向或纵向结构分别
使用 `vw`、`vh`。这些函数直接返回可用于声明式数值尺寸和即时绘制坐标的布局值，
不要再与 DPI 归一化的 `context.logicalSize` 混用。图像、媒体、时钟、乐器等视觉构图型
组件应优先采用比例布局，并让全部可见尺寸随宽高线性变化。仅当内容关系确实受益时，
才根据 `contentWidth/contentHeight` 的横纵比切换结构；木鱼等纵向构图可以在全部比例下
保持一种结构，频谱等横向内容可以通过清单限定可用格子范围。相同横纵比的不同尺寸应
呈现同一构图的等比缩放结果。

探测 `layout.referencePixels` 后，可用 `layout.rpx(value)` 直接按设计坐标书写
上述比例布局。宿主用标准网格单元 92×116、间距 8 和 manifest `defaultSize`
计算参考短边，再乘以“当前内容短边 / 参考短边”。例如默认 3×2 的参考短边为
240，`layout.rpx(16)` 在默认大小返回 16，在同宽高比且短边为 480 的 surface
返回 32；默认 2×2 的参考短边为 192。间距、行高、图标、描边、字体和命中区域
使用同一函数后，相同宽高比会保持完整等比。它接受绝对值不超过 1,000,000 的
有限数值，负值可用于相对偏移。该单位不决定结构分支，也不替组件限制无意义的
尺寸；木鱼可以始终保持纵向构图，频谱可在 manifest 中限制为横向跨度。

探测 `layout.referenceAxes` 后，可用 `layout.rpxX(value)` 和
`layout.rpxY(value)` 分别按 manifest `defaultSize` 的标准内容宽度和内容高度
缩放设计值。横向坐标、宽度和左右间距使用 `rpxX`；纵向坐标、高度和组件特有的
上下间距使用 `rpxY`。若 manifest 默认开启固定占位的桌面
底栏，`rpxY` 会自动从参考高度和当前高度中扣除对应占位，组件不需要自行补偿。
相同宽高比缩放时，`rpxX` 与 `rpxY` 的比例相同；圆形封面、唱片等需要严格
保持各向等比的装饰仍应使用 `rpx` 或 `vmin`。`rpxX/rpxY` 接受与 `rpx`
相同范围的有限数值。

`columns/rows/sizeClass` 返回跨度与尺寸档位。
`cellWidth/cellHeight/cellScale/cellGap/barHeight` 提供宿主网格指标。
`layout.cu(value)` 和 `layout.fontCu(value)` 只应用于组件自己定义、且明确要和宿主
网格指标对齐的内容，例如系统状态组件的卡片矩阵。日程、日历、列表、搜索、RSS、
启动器和便签的桌面主表面中，搜索框、输入框、普通按钮和单行条目的可见内容高度使用
`ui.metrics().layoutRowHeight`，外边距和行间距由组件按该行高的固定比例自行组合。
多行列表项可使用 `layoutRowHeight` 的明确倍数，月历网格则按扣除顶部内容行与组件自定
间距后的剩余矩形分配。行高已经随纵向跨度缓慢增长，不要再次乘 `rpxY`。组件特有几何
仍可使用 `rpxX/rpxY` 或百分比单位，
但任何纵向控件或正文行高都不应由宽度决定。

### `storage`

依赖分屏保存时，在清单的 `requiredFeatures` 中声明 `storage.monitor`。普通组件与单实例组件均可使用。
读取 `context.monitor.role`。它遵循宿主的屏幕顺序，`first` 为首屏或唯一屏幕，
`last` 为多屏时的末屏，`other` 为所有中间屏。没有显示器信息的预览使用 `first`。
此处按角色保存，显示器排序变化后沿用新角色对应的设置。

- `storage.monitorKey(key, role)` 返回可用于声明设置字段的键。首屏沿用 `key`，其余两种分别追加
  `_last`、`_other`。不要将生成的键用于其他数据。键仅使用 ASCII 字母、数字、下划线和连字符，
  加上后缀后最多 96 字节。
- `storage.getForMonitor(key, role)` 获取当前值。非首屏没有独立值或值为字符串 `"follow"` 时读取首屏。
  要区分跟随和显式选择相同值，用 `storage.get(storage.monitorKey(key, role))`。
- `storage.setForMonitor(key, role, value)` 只写该角色。传 `nil` 清除该键，非首屏即恢复跟随，
  首屏则清除共用值。沿用普通存储的类型、配额和写入限制。事务回调中使用事务对象与生成的键。

单实例包要跨显示位置共享这组设置，须把三个键逐一列入 `instanceSettings`，为实例页指定图标。
声明选项可用 `"follow"` 作为非首屏默认值。显示方式独立于布局里的添加、删除和显示范围，调整设置不会创建显示位置。

- `storage.get(key) -> SnowStateValue?`
- `storage.set(key, value)`：`value` 可以是 nil、boolean、有限 number、string、连续数组
  或字符串键对象，并立即原子持久化。
- `storage.remove(key)`、`storage.keys()`。
- `storage.transaction(function(tx) ... end) -> changed`：一次原子提交多个类型化
  写入；事务对象提供 `tx:get/set/remove`。

```lua
storage.transaction(function(tx)
    tx:set("item.42", { title = "Book tickets", done = false })
    tx:set("order", { 17, 42 })
    tx:remove("draft")
end)
```

事务内必须通过 `tx` 访问存储，不能嵌套事务，也不能混用全局
`storage.get/set/remove/keys`。回调抛错、最终快照超过配额或写盘失败时不会暴露部分
修改；配额在最终快照上检查，因此允许先暂存新键再在同一事务删除旧键。事务最多
1024 次操作；每实例最多 256 个键、每键 128 个有效 UTF-8 字节、每值 64 KiB、
总量 1 MiB。顶层字符串仍可使用完整的 64 KiB 单值配额；非字符串结构化值最多 256 个
节点、8 层和合计 16 KiB 的字符串内容。循环表、metatable、混合数组/对象、非有限数和
无效 UTF-8 会被拒绝。既有未标记值始终按原字符串读取；新字符串也保持原始字符串编码，
非字符串值使用宿主保留的实例元数据标记，避免把用户历史字符串误判成序列化对象。
对应 feature 为 `storage.transaction`、`storage.typed` 和
`storage.writeBudget`。

API v2 的 `storage.set/remove/transaction` 不能在 `render` 内调用；持久化只允许在
setup、事件、菜单动作或迁移回调等副作用阶段执行。预览和迁移使用隔离覆盖层，成功
后再由宿主决定是否持久化。存储 null 与缺失键都会由 `get` 返回 nil，需要区分时使用
`storage.keys()`。声明式 `password` 键是宿主管理的只读 secret reference：可以通过
`storage.get/keys` 读取引用，但 `storage.set/remove` 和事务写入会拒绝覆盖；秘密正文不属于
storage 值，预览中该键始终未设置。

每个真实实例可突发提交 32 次持久变化，之后每秒恢复 1 次；一次事务只计一次，未改变
的提交、预览和迁移覆盖层不计。超过预算时调用抛出包含建议等待毫秒数的稳定错误。
宿主 storage-bound 文本控件不占用 Lua 写入预算，用户输入不会因正常键速被拒绝。只在
值变化时写入；新组件不必再手工 `tostring/tonumber` 编解码结构化状态。

### `state`

`state` 是仅随当前组件 VM 存活的实例内存状态：

- `state.get(key, default?)` 返回深拷贝，未设置时返回默认值。
- `state.set(key, value)` 保存深拷贝；值没有变化时返回 `false` 且不重复失效。
- `state.remove(key)`、`state.has(key)`、`state.keys()`、`state.clear()`。

值支持 nil、boolean、有限 number、string、连续数组和字符串键对象。循环表、
metatable、混合数组/对象以及超出深度、节点、字符串或 256-key 实例配额的值会
被拒绝。真实变化会合并成宿主失效信号；它不会写盘，热重载或卸载后丢失。

### `shared` 同包实例共享

`shared.work` 是 API v2 的可选 feature。可降级的组件在 `optionalFeatures` 中声明，并用
`widget.hasFeature("shared.work")` 决定是否启用，缺少时沿用实例自己的缓存或流程。依赖共享
才能运行的组件在 `requiredFeatures` 中声明。同版本的
早期宿主可能没有此能力，依赖该接口的 Workshop 包应在支持它的宿主发布后分发。

同一个已加载包中，有效权限和已授权网络域相同的实例用同一组 `topic` 和 `key` 共享最新
内存快照，也可以请求执行一次更新。宿主按包标识、所在目录、版本、可用的包内容摘要及
实际加载的入口和模块内容确定包身份。选择会改变结果的数据作为 `key` 的组成部分，例如天气服务商、
地点和请求语言。实例仍各自维护显示样式、布局和其他个性化状态。快照存放在当前宿主
会话的内存里。使用默认缓存策略时，最后一个订阅离开后，新订阅可在 10 分钟内复用快照，
宿主可为容量提前淘汰空闲快照。组件只应共享可复制的数据，密钥、文件或秘密引用、任务 ID 等
凭据应留在当前实例。

| 调用 | 行为 |
| --- | --- |
| `shared.subscribe(topic, key) -> id` 或 `nil, error` | 创建当前实例的订阅，返回正整数 ID，同一实例重复订阅同一组 `topic` 和 `key` 时返回原 ID。订阅后可主动读取已有快照，需要更新时另行调用 `shared.request`。`topic` 为 1–64 ASCII 字节，字符限 `A–Z`、`a–z`、`0–9`、`_`、`.`、`-`。`key` 为 1–512 个 UTF-8 字节，不能包含 NUL。 |
| `shared.value(id) -> payload, revision, running` 或 `nil, error` | 读取最新字节串，没有快照时 `payload` 为 `nil`。`revision` 是条目的状态修订号，从 0 开始，执行状态和内容变化均可推进它。`running` 在请求等待分配或正在执行时为 `true`。 |
| `shared.request(id, maxAgeMs?) -> true` 或 `nil, error` | 请求更新。默认 `maxAgeMs=0`，即便已有快照也要求刷新。正值允许复用最大年龄内的快照，上限为 600000 毫秒。同键已有等待执行或正在执行的请求时合并。 |
| `shared.publish(id, runId, payload, complete?) -> true` 或 `nil, error` | 由持有本次执行的实例发布，数据为最多 1 MiB 的字节串。`complete` 默认 `true`，`false` 可在执行中发布阶段快照，此时必须传字节串。`payload=nil` 且 `complete=true` 时结束执行，保留最新快照及其原有时间。 |
| `shared.unsubscribe(id) -> boolean` | 取消当前实例的订阅，成功返回 `true`，其余情况返回 `false`。宿主在实例退出时自动解除订阅。 |

宿主异步投递以下事件，组件可以在 setup 中订阅，在事件回调中提交请求、启动任务和处理结果。

这些事件由宿主异步派发，不携带可信用户手势。

- `shared.run` 携带 `subscriptionId` 和 `runId`。每组 `topic` 和 `key` 同时由一个可见实例执行；
  暂时没有可见订阅者时，请求可以等待分配。
- `shared.cancel` 携带 `subscriptionId` 和 `runId`。执行实例隐藏或退出时，宿主可将工作交给
  其他可见订阅者。收到取消的实例应停止本次工作，后续回调继续携带原 `runId`，以便宿主拒绝
  已失效的发布。
- `shared.change` 携带 `subscriptionId`，发布者也可能收到。收到通知后调用
  `shared.value(subscriptionId)` 读取状态。快照、请求状态发生变化或新订阅加入已有条目时均可能
  收到通知，多次变化可以合并成一次通知。

成功刷新应以一次带字节串的完成发布收尾，只有完成发布才重置 `maxAgeMs` 使用的年龄。发布
阶段快照后，下一轮请求仍需等待成功完成才能按年龄复用该快照。初始化或任务失败时，生产者应
调用 `shared.publish(id, runId, nil)` 结束本次执行。作者可在快照中加入错误状态，供其他实例
按需显示。

例如，同地点的多个天气实例可在初始化时订阅同一查询。首次显示先读取现有快照，再调用
`shared.request(id, maxAgeMs)` 按新鲜度请求刷新。收到 `shared.run` 的实例执行网络查询和解析，
在任务完成时用该事件的 `runId` 发布结果。其他实例收到 `shared.change` 后读取结果并各自绘制。
发起任务仍遵循现有的权限和生命周期规则。预览和试加载期间共享操作不可用，`snowwidget test`
的纯 Lua 沙箱没有 `shared` 库。组件应在 `setup` 或事件处理等允许副作用的回调中更改订阅或执行状态。

宿主当前限制每个实例 16 个订阅、每组 `topic` 和 `key` 32 个订阅、全局 1024 个订阅。
同一已加载包和权限范围最多保留 64 个条目与 8 MiB 快照，全局最多保留 256 个条目与
32 MiB 快照。额度紧张时先释放空闲条目，仍超额则拒绝新增订阅或发布。

返回 `nil, error` 的接口使用稳定的错误码：

- `invalidArguments` 表示实参类型、数量或范围无效。
- `featureRequired` 表示清单缺少所用接口要求的 feature。`unavailable` 表示运行时未能建立共享作用域。
- `previewUnavailable` 表示当前是预览、试加载或隔离存储覆盖环境。`renderReadOnly` 表示组件在渲染阶段尝试修改共享状态。
- `quotaExceeded` 表示订阅、快照或读取快照所需的 Lua 内存超出额度。
- `invalidSubscription` 表示订阅不存在或不属于当前实例。`staleRun` 表示本次发布的执行 ID 已失效或不属于当前订阅。

#### `shared.work.recentCache` 最近成功快照

此 feature 扩展 API v2。组件须同时声明 `shared.work` 和 `shared.work.recentCache`，并以
`widget.hasFeature("shared.work.recentCache")` 探测宿主支持。在只支持 `shared.work` 的宿主上，
使用原有接口参数和 10 分钟的默认空闲缓存策略。依赖新能力的 Workshop 包应在支持它的宿主发布后分发。

- `shared.subscribe(topic, key, recentEntries)` 为当前共享作用域内的 `topic` 设置最近成功快照
  容量。`recentEntries` 是 1–32 的整数，活跃键和空闲键的保留快照共用这些名额。同一 `topic`
  存续期间，后续订阅应使用同一策略。若请求的策略与已有策略冲突，例如容量不同或混用默认与最近缓存，
  宿主返回 `nil, "cachePolicyConflict"`。
- `shared.publish(id, runId, payload, complete?, retain?)` 的 `retain` 默认 `false`。最近缓存主题
  可用 `retain=true` 标记应保留的成功结果，此时必须完成本次执行并提供字节串。阶段发布和失败结果
  可以更新当前订阅者看到的快照，之前保留的成功快照仍留在缓存中。
- `shared.value(id)` 对最近缓存主题额外返回第四项 `retained`。当前返回的快照属于保留成功结果时
  为 `true`，其余情况为 `false`。使用默认缓存策略的主题继续返回原有三项。

最后一个订阅离开某个键时，宿主恢复该键保留的成功结果供新订阅读取。如果该键没有保留的成功结果，
宿主释放该条目。保留快照可跨越同一次宿主运行中的长时间空闲。达到主题容量时，宿主优先淘汰最久未用
的保留快照。读取或按年龄命中保留快照，以及成功保留新快照，都会更新最近使用顺序。已有的作用域和全局
键数、字节额度仍适用，宿主可因此提前淘汰保留快照。活跃键失去保留名额时，当前订阅者仍可读取该键的
现有快照，但 `retained` 变为 `false`。

对最近缓存主题，只有明确保留的成功完成发布会为当前快照开始计龄。同一份成功快照从最近缓存淘汰后，
活跃订阅仍可按其原有成功时间判断 `maxAgeMs`。随后发布未保留的字节串会清除当前快照的成功时间。

例如，天气实例可把查询条件作为键，成功获取预报时调用 `shared.publish(id, runId, forecast, true, true)`。
从长沙切换到武汉再切回长沙时，实例可以先显示缓存中的长沙预报，再按 `maxAgeMs` 请求刷新。

### `system` 与 `time`

- `system.info()`：Windows、架构、宿主版本和部署模式。
- `system.capabilities(featureOrApi?)`：不传参数时同时返回宿主 feature 列表和完整的
  v2 系统函数、数据主题、任务契约；传 feature ID 或公开 API 名时返回单项状态。
- `system.uptime()`：毫秒与是否包含睡眠时间。
- `time.now()`、`time.monotonic()`。
- `time.parts(epochMilliseconds?, timeZone?)`。
- `time.format(epochMilliseconds?, options?)`。
- `time.add(epochMilliseconds, delta, options?)`、`time.compare(a, b)`。

时区参数接受 `local`、`utc` 或 Windows 时区键（例如
`Pacific Standard Time`、`China Standard Time`）。`widget.context().timeZone`
返回的键可直接传给上述接口；显式时区的拆分、格式化和日历加减会应用对应日期的
DST 规则。未知时区会被拒绝，不会静默回退到本地时区。

这些基础环境与时间接口不要求高风险权限。`system.capabilities("system.cpu")`
这类 API 名查询会同时返回 `feature`、`kind`、`hostAvailable`、`authorized`、
`permission`、`available/reason` 和刷新率或并发上限。`hostAvailable` 只表示宿主包含
该能力；硬件是否存在、provider 是否 warming/stale 仍由对应数据快照表达。
CPU、内存、网络、媒体和音频波形等状态应通过 `data.subscribe` 按需订阅，不能使用
已移除的同步 `sys` 代替。
在组件预览中，`time.now()`、无参数的 `time.parts/format`、`time.monotonic()` 和
`system.uptime()` 使用固定虚拟值，保证重复预览不会随等待时间变化；正式实例仍读取
宿主当前时间。可通过 `time.previewClock` feature 查询该保证。

### `calendar` 日期计算与选择

- `calendar.dateInfo("YYYY-MM-DD")` 返回年、月、日、星期和当月天数。
- `calendar.addDays(date, offset)` 返回偏移后的 ISO 日期，offset 范围为
  -366000 到 366000。
- `calendar.selectDate(date)` 改变 SnowDesktop 本地共享选中日期。

前两项是纯 Gregorian 日期计算；第三项只用于月历、日程等组件协同，不创建、修改或
删除日程。三者都不要求 `calendar.read/write`；读取选中日期和事件仍必须通过受
`calendar.read` 保护的 `data.subscribe`。

声明式 `select` 设置可用稳定的 `options` 值，并用等长的 `optionLabels` 提供当前语言
显示文本；宿主保存值而不是翻译，切换语言不会使现有设置失效。对应 feature 为
`settings.select.localizedOptions`。

#### 设置字段类型总表

`widget.define({settings=...})` 的字段类型限于下表。`view.textArea`、
`control.textArea` 是面板/桌面输入控件，**不是设置字段类型**。未知类型在运行期仍保留
既有文本回退；作者工具对可静态识别的 literal `widget.define` 设置表给出
`settings.unknown-type` 警告并列出允许类型，quality 会拒绝未解决的警告。
动态构造的 schema 不能仅凭静态 lint 无警告判定有效。

| type | storage／值通道 | 额外 feature | 约束 |
| --- | --- | --- | --- |
| `text` | 普通字符串 | 基础设置能力 | `minLength/maxLength/required` |
| `password` | 宿主 secret reference | `settings.secretReference` | `required`；无明文 default/preset |
| `bool` | 普通布尔的字符串编码 | 基础设置能力 | `required` 表示必须为 true |
| `int` | 普通十进制整数字符串 | 基础设置能力 | `min/max`，整数输入 |
| `float` | 普通数字字符串 | 基础设置能力 | `min/max/step` |
| `range` | 类型化 number | `settings.range` | `min/max/step` |
| `color` | 普通颜色数值字符串 | 基础设置能力 | `0..0xFFFFFF` |
| `select` | 稳定选项字符串 | 本地化标签需 `settings.select.localizedOptions` | `options/required` |
| `multiSelect` | 类型化字符串数组 | `settings.multiSelect` | `options/required` |
| `url` | 普通字符串 | `settings.url` | URL 格式、长度、`required` |
| `date` | 普通 `YYYY-MM-DD` 字符串 | `settings.date` | 日期格式、长度、`required` |
| `time` | 普通 `HH:MM` 字符串 | `settings.time` | 时刻格式、长度、`required` |
| `duration` | 指定单位的整数字符串 | `settings.duration` | `unit/min/max/step` |
| `appSearch` | 显示名与搜索字符串 | `settings.appSearch` | `searchKey` |
| `appReference` | 宿主 binding 的 opaque 引用 | `settings.appReference`、`slots.model` | binding、`required` |
| `desktopItemReference` | 宿主 binding 的 opaque 引用 | `settings.desktopItemReference`、`slots.model` | binding、`required` |
| `fileReference` | 宿主 binding 的 opaque 引用 | `settings.fileReference`、`slots.model` | binding、`required` |
| `folderReference` | 宿主 binding 的 opaque 引用 | `settings.folderReference`、`slots.model` | binding、`required` |
| `fileHandle` | 宿主文件 handle | `settings.fileHandle` | `access/extensions/required` |
| `folderHandle` | 宿主目录 handle | `settings.folderHandle` | `access/required` |

声明 `required/minLength/maxLength` 还需 `settings.validation` 和本地化
`validationMessage`；长度限制仅用于 `text/url/date/time`。各类型的边界、选择器与持久化
细节见下文，表中的“基础设置能力”不表示新增 feature。

API v2 还提供以下普通值设置控件：

- `url`：空值或不超过 2048 字节、带 authority 且不含空白和反斜杠的 `http://` / `https://` URL；
- `date`：空值或严格 Gregorian `YYYY-MM-DD`；
- `time`：空值或 24 小时制 `HH:MM`；
- `duration`：非负整数时长，`unit="seconds"|"minutes"|"hours"` 指定保存单位，省略时为秒。
  `default/min/max/step` 均使用该单位；省略时 min 为 0、max 为不超过 99:59:59 的最大整单位、
  step 为 1、default 为 min。上下限和步长必须为整数，值必须位于上下限内并相对 min 对齐步长。
  设置页使用时、分、秒输入，精度由 unit 决定，不受一天 24 小时限制；合法输入停顿后自动保存。
  沿用普通整数设置的十进制字符串存储，读取时使用 `tonumber(storage.get(key))`；从旧 range
  升级时兼容已有带类型标记的数字，并在正常写入时转为普通整数存储，不更改键和数值单位。
  这是 API v2 的新增 `settings.duration` feature。组件须声明该 requiredFeature 与
  `minHostVersion="1.0.11.0"`；同版本早期构建可能不含该能力。官方社区组件必须在支持该能力的
  宿主交付之后发布，旧宿主缺少 feature 时拒绝加载，不将时长回退成时刻；
- `range`：声明有限的 `min <= max` 和正 `step`，省略 `step` 时默认为 `0.1`，宿主对值钳制并吸附到步长；需要整数步长时显式声明 `step = 1`；
- `multiSelect`：声明 1-64 个唯一稳定 `options`，可配等长本地化 `optionLabels`，`default`
  与 preset 值均为这些选项组成的无重复数组。

`float` 设置的宿主滑杆和数字输入同样在省略 `step` 时使用 `0.1`；`int` 设置仍按整数调节。

动态数据可用 `settings.dynamicOptions` feature。Lua 声明的 `multiSelect` 字段设置
`dynamicOptions = true` 后，可在 setup 或事件回调中调用
`widget.setSettingOptions(key, options, optionLabels?, defaults?) -> ok, error?`。
选项为最多 64 个唯一稳定字符串，每个最多 128 字节。标签最多 1024 字节，可省略或与选项等长。
默认值为选项子集，省略时为空。空选项列表会隐藏该设置行，之后可以用新列表恢复。
更新只影响当前实例在设置界面和控制目录中的选项与默认值。原有保存值保留，
仍须从当前选项中提交新值。需要显示已选但暂不可用的值时，可把该值及其状态标签保留在列表里。
更新不会触发 `settings.changed`，非法更新保留上一版选项。组件可将该 feature 声明为可选，
探测后启用原生控件，同时在旧宿主保留自己的选择界面。

`url/date/time` 通过 `storage.get` 返回 string，`range` 返回 number，`multiSelect` 返回
string[]；后两项使用 `storage.typed` 持久化，首次读取默认值、应用 preset、恢复默认以及用户修改
保持相同 Lua 类型。无效清单或 preset 会使组件加载失败；设置页不会提交输入过程中的无效
URL、日期或时间。对应 feature 分别为 `settings.url`、`settings.date`、`settings.time`、
`settings.range`、`settings.multiSelect`。

外观 preset 的 `values` 可声明宿主管理的 `__contentTheme=0|1`：`0` 表示浅色/白色前景，
`1` 表示深色/黑色前景。宿主在应用该 preset 时同步组件语义前景、底部标题、拖拽点和缩放手柄；
未声明时继续继承当前全局前景。组件 Lua 不得通过 `storage` 读写该键。

设置字段可提供不超过 2048 字节的本地化 `description`，宿主在控件下方以辅助文本显示。
`settings.groups` 按声明顺序定义最多 32 个分组，每组包含稳定 ASCII `id`、本地化 `label`、
可选 `description`，以及 `collapsible/defaultExpanded`；字段用 `group=id` 加入分组。未分组字段
保持声明顺序并显示在分组前，同一分组内也保持字段声明顺序。重复 group/field ID、未知 group 或
超长文本会使组件加载失败。对应 feature 为 `settings.description`、
`settings.groups`。

```lua
settings = {
    groups = {
        {
            id = "content",
            label = l10n.tr("widget.settings.content"),
            description = l10n.tr("widget.settings.content_help"),
            collapsible = true,
            defaultExpanded = true,
        },
    },
    fields = {
        {
            key = "feedUrl",
            type = "url",
            label = l10n.tr("widget.settings.feed"),
            description = l10n.tr("widget.settings.feed_help"),
            group = "content",
        },
    },
}
```

字段校验由宿主执行。`text/url/date/time` 可声明 `minLength/maxLength`（0-2048，按 Unicode
code point 而不是 UTF-8 字节计数），任意字段可声明 `required=true`；`bool` 的 required 表示
必须为 true，password、filesystem handle 和实体 reference 表示必须已有宿主管理值。只要声明
`required/minLength/maxLength`，就必须同时提供组件自行本地化的 `validationMessage`。文本输入在
满足约束前只保留为设置页草稿，不写入组件 storage；其他控件或宿主管理值不满足 required 时，
宿主在字段下显示同一错误文本。对应 feature 为 `settings.validation`。

字段可通过另一个已声明字段控制可用性或可见性：

```lua
settings = {
    fields = {
        {
            key = "advanced",
            type = "bool",
            label = l10n.tr("widget.settings.advanced"),
            default = false,
        },
        {
            key = "endpoint",
            type = "url",
            label = l10n.tr("widget.settings.endpoint"),
            required = true,
            validationMessage = l10n.tr("widget.settings.endpoint_invalid"),
            dependsOn = "advanced",
            showWhen = {
                key = "advanced",
                operator = "truthy",
            },
        },
    },
}
```

- `dependsOn="key"` 是 `enabledWhen={key="key", operator="truthy"}` 的简写，两者不能并用；
- `showWhen` 为 false 时不渲染字段，`enabledWhen` 为 false 时保留但禁止编辑；两者都保留已有值；
- `equals/notEquals/contains/notContains` 接收一个 `value`，`oneOf/notOneOf` 接收 1-64 个值；
- `countEquals` 比较 `multiSelect` 的已选项数量，`value` 为 0 到 64 的整数。使用前探测 `settings.multiSelect.countCondition`。
  `value={数量, 分隔符}` 改为按组选中计数。每个选项取第一个分隔符前的前缀，缺少分隔符时用完整值。分隔符长度为 1 到 8 字节。
- `set/unset/truthy/falsy` 不接收 `value`；`contains/notContains` 只用于 multiSelect，select 与
  multiSelect 的比较值必须来自其稳定 `options`；
- password、file/folder handle 与实体 reference 只能参与 `set/unset/truthy/falsy`，条件不会
  取得它们的 secret、handle 或 reference；
- 条件只能引用其他已声明字段。未知键、自引用、类型不兼容或跨多字段形成的循环都会使组件
  加载失败。

使用前分别探测 `settings.dependencies`（`dependsOn/enabledWhen`）和 `settings.showWhen`。

布尔设置可以声明 `permissionOnEnable = "audio.playback"`。对应权限须列在组件的
`optionalPermissions`。设置页显示当前开关值。用户打开开关时，宿主只请求该项权限。
授权成功后宿主继续打开原实例的开关，取消时维持关闭。开关已打开但缺少权限时，
设置页会显示「需要授权」按钮，用户也可以直接关闭开关。
原生执行使用专用确认，勾选权限并显示警告后开始倒计时。权限作用于组件包，开关值作用于当前实例。
代码或预设打开绑定开关时必须已有授权。旧版本沿用以 `widget.hasPermission()`
判断功能可用性的逻辑。清单可选声明 `settings.permissionOnEnable`，并用同名 feature 探测支持。

`settings.permissionByValue` 支持根据下拉选项请求单项授权。`select` 的
`permissionByValue` 用选项保存值作为键。布尔字段可以同时声明 `permissionValueFrom`，
指向同一组件的 `select` 字段，这样打开开关时会按该字段的当前值查找权限。
例如，下列字段可分别请求性能或电池读取权限。

```lua
{ key = "metric", type = "select", default = "cpu", options = {"cpu", "battery"},
  permissionByValue = {cpu = "system.performance.read", battery = "system.power.read"} },
{ key = "moreInfo", type = "bool", default = false, permissionValueFrom = "metric",
  permissionByValue = {cpu = "system.performance.read", battery = "system.power.read"} },
```

映射中的权限必须列在 `optionalPermissions`，未映射的选项无需授权。
用户选择缺少权限的选项或打开关联开关时，设置页先显示单项授权。用户批准后才保存目标值，
取消时保留原值。已开启的关联开关同样可以通过「需要授权」按钮申请权限。
预设与应用控制写入要求已有授权。清单可选声明
`settings.permissionByValue`，在旧宿主上仍用 `widget.hasPermission()` 判断功能可用性。

Lua 声明的 `settings.presets` 也可以用相同的 `showWhen` 条件语法，能力名为
`settings.presets.showWhen`。条件读取已声明字段的当前值。条件不满足时，设置页的预设列表和
应用控制目录省略该预设，显式应用该预设的请求也会被拒绝。可选列表的变化不写入已存值，
带 `default=true` 的预设仍用于初始化默认值。兼容旧宿主时，用
`widget.hasFeature("settings.presets.showWhen")` 检测能力后再声明条件。

`appSearch` 设置使用 `key` 保存用户选中的应用显示名，使用 `searchKey` 保存搜索文字；
宿主复用应用索引并在后台完成匹配，在设置页直接显示候选项。`emptyLabel` 和
`noResultsLabel` 必须使用组件清单中的本地化文本。该控件只负责设置交互；组件运行时仍应
通过 `app.search` 获取当前实例的 opaque `ref`，并在可信用户动作中用 `app.launch` 启动。
对应 feature 为 `settings.appSearch`。

`appReference` 是持久应用引用选择器，不保存显示名、路径或 AUMID。字段必须提供稳定的
`key` 和 `binding`；`binding` 必须指向 manifest 中接受 `app.reference` 且
`replacePolicy="allow"`、且只接受 `app.reference` 的单项槽位；一个 binding 不能被多个实体设置字段复用：

```lua
settings = {
    fields = {
        {
            key = "primaryAppPicker",
            label = l10n.tr("widget.primary_app"),
            type = "appReference",
            binding = "primaryApp",
            emptyLabel = l10n.tr("widget.primary_app_empty"),
            noResultsLabel = l10n.tr("widget.no_apps"),
        },
    },
}
```

宿主在设置页搜索自己的应用索引；选择、替换和清除直接提交到逻辑槽位事务并进入同一
撤销历史，搜索文字只保存在临时 UI 状态。`default`、preset、普通 storage 和组件预览都不
接触引用内容；`storage.get/transaction:get` 对字段 `key` 返回 nil，写入或移除该键会被拒绝。
组件用 `slots.binding("primaryApp"):item()` 读取宿主持久 opaque
`reference`；项目的 `availability` 为 `available` 或 `unavailable`，应用索引变化时宿主会重新核对，
不可用引用不能交给 `app.launch`。选择器本身不要求 `app.discovery`，但启动仍要求
`app.launch` 权限和当前可信用户手势。对应 feature 为 `settings.appReference`，并同时依赖
`slots.model`。

其余单实体选择器使用相同的 host-owned binding 契约：

| 设置类型 | binding 必须接受 | 宿主选择范围 | feature |
| --- | --- | --- | --- |
| `desktopItemReference` | `desktop.item` | SnowDesktop 当前桌面、集合和 Dock 中的项目 | `settings.desktopItemReference` |
| `fileReference` | `filesystem.reference` | 快速导航与 Everything 结果中的文件 | `settings.fileReference` |
| `folderReference` | `filesystem.reference` | 快速导航与 Everything 结果中的文件夹 | `settings.folderReference` |

三个字段都要求 binding 只接受表中对应 kind、使用 `replacePolicy="allow"`，并提供
`binding`、`emptyLabel`，不接收 default 或
preset。设置页的 `...` 打开宿主选择器，`×` 按 manifest 的 `allowClear` 清除；文件和文件夹
即使共享 `filesystem.reference` kind 也会在候选生成和结果列表两层严格过滤。宿主在实例加载及
桌面内容变化时重新检查路径存在性和文件/文件夹类型；失效引用变为 `unavailable`，不能交给
`shell.openItem/revealItem`。这些选择器只授予所选引用，不授予目录枚举或文件内容读取权限。
运行时仍统一通过 `slots.binding(bindingId):item()` 读取，不通过设置字段的 storage key。

`password` 设置由宿主显示遮罩输入框并使用 Windows DPAPI 写入独立私有状态文件；不要提供
`default`，也不要把该键写进 preset。输入框失去焦点时提交新值，右侧 `×` 清除已有值。
Lua 的 `storage.get(key)` 只能得到形如 `secret:v1:…` 的实例作用域 opaque reference，未设置时
返回 nil；没有 `secrets.reveal()`，引用不能跨包或跨组件实例解析，也不会进入组件预览、普通
storage、日志或 `.snowbackup` 数据目录。对应 feature 为 `settings.secretReference`。

`fileHandle` 与 `folderHandle` 把系统文件选择器直接放进设置页。字段声明 `key`、本地化
`label/emptyLabel` 和 `access="read"|"write"|"readWrite"`（默认 `read`）；`fileHandle`
还可声明最多 16 个安全 `extensions`，开头的点可省略，`folderHandle` 不接收扩展名。
`fileHandle` 的 `write` 使用保存选择器，`read` 与 `readWrite` 选择现有文件；`folderHandle`
始终选择目录。

用户选择后，`storage.get(key)` 与 `storage.transaction(function(tx) tx:get(key) end)` 返回绑定
当前包和实例的 opaque filesystem handle，未选择或授权失效时返回 nil；`storage.keys()` 仅在
已选择时列出该字段。字段不接收 default/preset，不能由 Lua 写入或移除，也不进入组件预览。
每个字段取得独立 handle，替换或点击 `×` 会取消仍使用旧 handle 的任务与目录监听并撤销旧授权；
Lua 调用 `filesystem.release` 释放这种宿主管理 handle 会得到 `hostManagedReference`，只能由用户在
设置页撤销。宿主持久化的字段映射和句柄仓库不向 Lua 暴露路径。

选择器本身只授予用户选中的对象；后续 `filesystem.stat/list/read/write` 仍分别受
`filesystem.userSelected.read/write` 权限、handle kind/access 和任务配额约束。对应 feature 为
`settings.fileHandle`、`settings.folderHandle`。

### `l10n`

- `l10n.tr(literalKey, ...)`、`l10n.language()`。
- `l10n.formatNumber`、`l10n.formatBytes`、`l10n.formatDuration`、
  `l10n.formatRelativeTime`、`l10n.formatList`。

所有用户可见文本都应使用清单 `locales` 中存在的字面量 key。宿主语言文件不是
组件翻译目录。

`l10n.tr` 最多接受 64 个替换参数。模板最多 64 KiB，参数转换后的总字节数最多
64 KiB，最终输出最多 64 KiB；超限返回可由 `pcall` 捕获的错误。`{0}`、`{1}` 等
占位符只在原模板中匹配一次；参数内容中的占位符保持原样，不继续展开。

### `module` 与 `resource`

`module.require("modules/example.lua")` 只能在入口脚本求值期间加载包内 `.lua`
文本模块；不接受 Lua 二进制字节码。结果按实例缓存。每个实例最多加载 64 个模块、
模块内容合计不超过 4 MiB，单个文件不超过 1 MiB；嵌套加载也计入这些限额。
加载失败的模块可重试，其已成功加载的子模块仍保留缓存并占用配额。
禁止循环依赖、包外路径以及 `require/package/io/os/load`。

资源必须在 `widget.json` 中声明，例如：

```json
"resources": {
  "logo": { "type": "image", "path": "assets/logo.png" },
  "display": {
    "type": "font",
    "path": "assets/Display.ttf",
    "license": "OFL-1.1"
  }
}
```

入口加载时创建句柄：

```lua
local logo = resource.image("logo")
local display = resource.font("display")

-- 同一句柄可进入声明式视图；Lua 不会获得资源路径。
view.image({ key = "logo", source = logo, alt = "SnowDesktop" })
view.text({ key = "title", text = "SnowDesktop", font = display })
```

可用 `resource.exists(name)` 和 `resource.status(handle)` 查询。默认句柄在入口求值期间同步创建，
所以状态只会是 `ready` 或带 `error = "unavailable"` 的 `error`，不会留下需要轮询的
`pending`。创建失败会拒绝本次 VM 加载，并以 `resource.image: code` 或
`resource.font: code` 抛出稳定错误：`loadPhaseRequired`、`invalidName`、
`notDeclared`、`typeMismatch`、`hostUnavailable`、`unavailable`、
`quotaExceeded`、`decodeFailed`、`deviceUnavailable`、`fontLoadFailed`；
`resource.status` 对错误参数使用 `invalidHandle`。资源路径、数量、
文件大小、图片像素、字体格式与许可字段受包校验器限制；不允许绝对路径、父级
跳转、符号链接、junction 或其他重解析点。

资源名在 VM 建立时一次性解析为宿主私有路径；`resource.exists` 只查询已验证的清单，
不会在 `view/render` 回调中访问文件系统。`resource.image` 在入口加载期计算内容 SHA-256，
保留不可变的压缩源快照；默认调用仍同步完成解码和设备检查，失败时拒绝本次 VM。
成功 VM 保存资源名对应的内容键，因此同一路径热重载不会误用旧像素，失败的新 VM 也不会
改变仍在运行的旧实例。绘制和 D2D 设备重建使用内存快照，不重新读取已改变或已删除的文件。
失败加载、热重载、卸载和关机会释放当前 VM 创建的句柄，最后一个同内容句柄释放后回收
其快照、CPU 像素和 D2D 位图；`resource.font` 仍在入口加载期完成私有字体集合创建。

宿主按图片内容共享解码像素，合并当前可见组件和 surface 的最大物理像素需求，按分辨率档位
重建。尺寸增大时准备更高档位，缩小或隐藏后等待约两秒稳定期再降档或回收；同一档内的尺寸
变化不重复解码。原始宽高比、`fit="none"` 的固有尺寸和裁剪语义保持不变，最近邻绘制保留
原始像素采样。升级期间继续使用旧位图，结果完成后刷新引用该图片的视图。像素回收不会让
已验证资源重新变成 `pending`，压缩快照保留到最后一个引用实例卸载或重载。默认和懒解码
都在创建句柄时按原图尺寸预留额度。宿主按实例分别计量，单张图片最多 64 MiB 解码像素，
每个实例最多 128 MiB 解码像素和 128 MiB 压缩快照。同一实例引用相同内容只计一份。
超过额度会暂停该实例，桌面显示具体原因。用户可在暂停卡片选择「始终忽略」并重新加载；
此选择仅适用于该实例，宿主重启后仍然有效。

#### 图片加载与解码策略

需要懒解码时，先探测 `resource.image.lazy`，在入口加载期显式选择：

```lua
local lazy = widget.hasFeature("resource.image.lazy")
local sky = lazy and resource.image("sky", {lazy=true}) or resource.image("sky")
```

`{lazy=true}` 在加载期保留快照并校验格式元数据及配额，像素内容在首次绘制该句柄时按需
解码。桌面宿主在后台解码并唤醒重绘，等待期间该图片绘制为空操作；组件可继续绘制上一个
已就绪背景。独立预览会在其隔离进程内完成首次请求，保证一次性导出包含图片。
尚未使用或首次解码未完成时，`resource.status(handle).state` 为 `pending`；首次成功后为
`ready`，解码失败为带 `error="unavailable"` 的 `error`。句柄不会自行要求轮询或启动定时器，
使用场景由绘制决定。损坏的像素数据可能在首次解码时才报错，不能把懒句柄的创建成功当作
完整解码验证。第二参数仅接受可选布尔字段 `lazy`，无效选项报 `resource.image: invalidOptions`。
可用选项见下文。默认调用的加载阶段报错语义保持不变。

支持 `resource.image.lazy` 的宿主还会在图片状态中返回布尔字段 `resident`，表示当前有可用的
解码像素。已验证图片的像素被回收后仍为 `ready`，但 `resident=false`；再次绘制会请求恢复。
需要保留上一张背景的组件应同时检查 `state=="ready"` 和 `resident~=false`，直到新图像素就绪。

此能力是 API v2 的可选扩展，不提高 `apiVersion`。旧宿主（包括同版本号的早期构建）不支持
该 feature 时必须使用原调用；不要仅根据版本号传入新选项。官方社区组件采用此能力时应先
交付对应宿主，再发布组件，或像上例保留可运行的降级路径。

### 按需读取包内图片

`resource.image(name, {onDemand=true})` 在入口加载阶段创建一个清单资源引用。
桌面宿主在首次通过 `draw.image`、`draw.imageFit` 或 `view.image` 绘制时，
从当前包版本读取图片元数据，再按绘制分辨率异步读取和解码。等待期间图片为空，
结果就绪后宿主请求重绘。独立预览在该次绘制内完成读取和解码。菜单图标仍使用默认图片句柄。

引用创建时不保留压缩图片或预留像素额度。解码时按当前像素尺寸检查该实例的额度，
超过额度会暂停实例。最后一个绘制面停止请求该图片约两秒后，宿主释放解码像素、
缓存位图和对应额度。下一次绘制会重新读取磁盘。静态缓存绘制面在继续展示期间保留图片需求。

`resource.status(handle)` 在尚未绘制、等待解码、读取中或回收后返回
`state="pending", resident=false`。读取或解码失败返回 `state="error"`。
查询状态本身不会触发读取。开发目录中的素材变化应通过组件热重载重新绑定。
同一资源名在一个组件实例内须使用同一种读取模式。两个选项都为 true 时返回 `invalidOptions`。

该能力属于 API v2 增量扩展。组件可在 manifest 中声明 `resource.image.onDemand`，
或者先通过 `widget.hasFeature("resource.image.onDemand")` 探测，并在旧宿主上选择可用的素材和加载方式。

#### 运行时 RGBA 图片

探测 `resource.image.rgba` 后，`resource.createImage(width, height, rgba)` 创建
当前 Lua 实例的图片句柄，`resource.updateImage(image, rgba)` 替换同一张图的全部像素。
宽高各为 1–512 的整数，创建后固定。`rgba` 是自上而下、每行从左到右的二进制字符串，
每像素依次为 R、G、B、A 四字节，使用直通 alpha，行之间无填充，长度必须等于宽 × 高 × 4。
可以在入口或 `setup` 预建少量句柄，并在动画帧或其他绘制之外的事件中更新。
更新后由调用方按需要调用 `widget.invalidate()`，宿主在下次绘制时上传最新像素。

同一实例最多保留 16 张且合计 4 MiB，整个宿主最多 128 张且合计 16 MiB，按像素字节计。
加载失败、热重载或卸载会释放该 VM 的句柄。句柄可传给 `resource.status`、`draw.image`、
`draw.imageFit`、`draw.imageRegion` 或 `view.image`，只在创建它的实例中使用，勿写入 `storage`。
创建和更新在参数或资源错误时抛出 Lua 错误。`invalidDimensions` 表示宽高超出范围，`invalidDataLength` 表示字节数不匹配，`invalidHandle` 表示更新目标不是当前 VM 创建的 RGBA 图片，`quotaExceeded` 表示创建会超出额度。活动绘制期间创建和更新返回 `renderReadOnly` 错误。旧宿主可加载包内 PNG。

```lua
local sprite = resource.createImage(2, 1, string.char(255, 80, 20, 255, 0, 0, 0, 0))
-- In an event outside rendering:
resource.updateImage(sprite, string.char(24, 200, 255, 255, 0, 0, 0, 0))
widget.invalidate()
```

## 添加预设（`widget.creationPresets`）

显式默认尺寸、预览尺寸和有限边界的行列使用 1–8。省略 `minSize` 时使用 1 × 1。
省略 `maxSize`，或在 schema 允许的最大尺寸轴上设为 `0`，表示不额外限制该轴。
`previewData.variants` 最多提供四个可选起始尺寸。其 `storage` 仅用于预览，
不会复制到新实例。

默认尺寸与预设尺寸支持能力 `widget.size.aspectRatio`，API/schema 仍为 2。
例如 `"defaultSize":{"rows":2,"aspectRatio":1}` 固定高 2 格，添加时按目标屏幕
实际网格尺寸和间距选择最接近 1:1 的列数。也可定义
`{"columns":3,"aspectRatio":1.7777777777777777}`，固定 3 列并求最接近 16:9 的行数。
`aspectRatio` 是有限正数（外框宽/高）；必须且只能提供 `rows` 或 `columns` 其中一轴，
该轴为 1–8 的整数。另一轴在可用页面、1–8 格及组件 `minSize/maxSize` 范围内选择，
以实际宽高比绝对误差最小为准；误差相同时选更小的跨度。固定轴同样受页面与边界约束。

此写法可用于 `defaultSize`、`previewData.variants[].size`、`creationPresets[].size`。
内容预设 `size` 优先于尺寸预览预设，未提供时沿用对应尺寸预设或默认尺寸。
内容预设也可使用 `"size":{"columns":3,"rows":2}` 覆盖初始格数。
使用比例定义或内容预设尺寸覆盖时，必须在 `requiredFeatures` 中声明
`widget.size.aspectRatio`。旧的 `columns/rows` 清单继续按固定格数工作；
旧宿主及同版本早期构建不支持新能力时会拒绝加载，分发组件前须先发布支持它的宿主。

添加预览与实际添加使用同一换算规则，点击添加时会按当时的目标网格重新解析。
没有目标屏幕的离屏工具使用标准 92×116、间距 8 的网格作为参考。
组件保存的仍是整数网格跨度；本能力不锁定后续缩放比例，不重排已有实例，
也不改变 Lua 绘制、布局单位或渲染规则。

清单的 `creationPresets` 注册可在“添加组件”预览中切换的内容预设。它与
`settings.presets` 外观主题分开，不向主题菜单添加项目，也不改变材质或前景。
必须在 `requiredFeatures` 中声明 `widget.creationPresets`；API/schema 保持 v2。
不支持该能力的旧宿主或同版本早期构建会拒绝加载，不能仅凭版本号判断支持情况。

```json
"creationPresets": [
  {"id":"cpu", "title":"CPU", "titleKey":"monitor.cpu", "values":{"metric":"cpu"}},
  {"id":"gpu", "title":"GPU", "titleKey":"monitor.gpu", "values":{"metric":"gpu"}}
]
```

支持 1–32 个预设，`id` 在清单内唯一，仅使用字母、数字、`-`、`_`，最多 64 字节。
`title` 为必填回退文字，`titleKey` 按组件本地化目录翻译。每项 `values` 包含
1–64 个以字符串编码的普通设置值；键最多 128 字节，值最多 16 KiB，总量最多 64 KiB。
普通 `select`、文本、布尔、整数等设置使用各自原有的字符串编码。密码、文件系统句柄、
实体引用、宿主外观键、typed range 和 multiSelect 不属于此通道。

宿主在隔离预览中按组件实际设置 schema 校验值，点击添加后重新按当前声明校验，
再以普通设置事务保存到新实例。校验或保存失败时不创建带错误预设的桌面对象。
`previewData.storage` 及尺寸方案的示例存储保持隔离，不会随添加写入。未声明
`creationPresets` 的组件继续使用原有的尺寸预览和默认添加行为。
社区包要求此能力前，应先发布支持它的宿主，再发布组件。

## 清单 v2 最小要求

```json
{
  "schemaVersion": 2,
  "id": "f527797f-a986-4ad1-a58d-250ef91f53d3",
  "slug": "my-widget",
  "name": "My Widget",
  "nameKey": "lua_widget.my_widget.name",
  "version": "1.0.0",
  "apiVersion": 2,
  "dataVersion": 1,
  "entry": "main.lua",
  "minHostVersion": "1.0.4.0",
  "author": "Your Name",
  "license": "MIT",
  "description": "A short English fallback.",
  "descriptionKey": "lua_widget.my_widget.description",
  "requiredFeatures": ["draw.immediate", "lifecycle.event", "lifecycle.model",
    "l10n.basic", "schedule.basic"],
  "optionalFeatures": [],
  "resources": {},
  "slots": {},
  "permissions": [],
  "optionalPermissions": []
}
```

`schemaVersion` 与 `apiVersion` 必须同时为 2。`requiredFeatures` 不受支持时包
无法激活；`optionalFeatures` 用于可降级能力。基础时钟、绘制、上下文和包资源
不应声明高风险权限。

### 删除实例前的数据丢失确认

保存用户内容的组件可在清单顶层声明 `"confirmRemoval": true`，并必须把
`widget.confirmRemoval` 加入 `requiredFeatures`。字段只接受布尔值，缺省或
`false` 保持直接删除。无需存储迁移，`schemaVersion/apiVersion` 仍为 2。

从支持该能力的 1.0.7.0 宿主开始，用户通过宿主菜单删除实例时，会先显示宿主本地化
的数据丢失提示，默认选中“取消”。取消、关闭弹窗或创建弹窗失败都不会删除实例或其数据；
只有明确选择“删除”才清理实例。脚本加载失败或禁用时仍读取包清单；包元数据不可用时
宿主也会提示。提示不依赖 Lua 回调，组件不能绕过用户的取消决定。

该开关针对宿主删除整个实例，不改变脚本内部清空内容、普通卸载/重载、包管理或全局
数据重置流程。待办和便签内置包已开启。组件作者应把 `minHostVersion` 设为
`1.0.7.0` 或更高；旧宿主及缺少该能力的同版本早期构建会因必需能力缺失而拒绝激活，
不能只按版本号判断支持。已有布局在旧宿主中仍可能提供删除入口，因此此声明不保证
降级宿主后的数据保护；依赖此能力的组件应与支持它的宿主一起或之后发布。

## 当前明确未开放

当前沙箱不提供已移除的同步 `desktop`、`media`、`http` 和 `sys` 库，也不提供任意
原始键盘事件、原生 UI Automation 对象、系统路径、Shell verb、进程、WMI、注册表或
原生句柄。声明式 `view.tree.core`、宿主生成的 UI Automation 语义、元素级交互和独立
右键菜单已经开放；组件只能声明语义，不能直接操作 UIA Provider。

剪贴板、文件选择/句柄访问、应用/桌面搜索与启动、媒体控制、通知、HTTP 请求和系统状态
均已通过 `task.start` / `data.subscribe` 的窄能力开放，并继续受清单权限、可信手势、额度、
取消和预览无副作用策略约束。尚未出现在 `system.capabilities()`、feature 目录和 LuaLS 中的
能力仍视为未开放；不要根据权限词汇自行推测函数名。


### `ui.datePicker` 日期与范围选择

新增 capability `ui.datePicker`，API v2。参考 Ant Design DatePicker / RangePicker 的
单日期、范围、输入校验、清空与确认交互（https://ant.design/components/date-picker/），
实现使用宿主现有声明式控件，不引入浏览器或前端运行时。

在 setup 或打开面板的 event 中创建 `ui.datePicker(options)`，不要在 view 中重建。
`key` 为 1–80 字节的实例内唯一标识；`todayDate` 为当前本地 ISO 日期。
`mode` 为 `single`（默认）、`range` 或 `multiple`；value 分别为 ISO 字符串、
`{startDate,endDate}` 或按升序排列的 ISO 日期数组。multiple 最多选择 366 天，
点选日期切换选中状态，确认后返回排序数组；需要额外检测 `ui.datePicker.multiple`
capability。`minDate/maxDate` 为包含端点的日期边界，
`disabledDates` 最多 366 项；范围不能跨越禁用日期。`firstDayOfWeek` 为 1（周日）至 7。
只支持公历日粒度，不隐式创建日程或改变宿主日程选中日期。

- `picker:view({rowHeight=ui.metrics().layoutRowHeight})` 返回可用于 panel 或桌面的声明式树。
- `picker:handle(event)` 处理本选择器 action，返回 `{handled,changed,value}`；无关事件返回 nil。
  `changed=true` 才表示提交成功，组件自行持久化 value。需按正常事件流程 invalidate。
- `picker:draftValue()` 保留无效手输文本；`picker:validation()` 返回本地化错误或 nil。
- `picker:value()` 返回上次有效提交的独立副本；`picker:setValue(value)` 拒绝无效值，保留原状态。
- `needConfirm` 默认 true，确认前不改变已提交值；false 时有效输入和完整选区即时提交。
- `allowClear` 默认 true，清空值为 `""` 或两个空端点；false 时空值不能提交。
- 范围反向点选自动排序；手输反向区间保留输入并提示错误。选择完整范围后再次点选开始新范围。
- `disabled=true` 禁止交互；可直接输入年份并选择月份，或逐月翻页；“今天”定位今天所在月份。
- 宿主提供全部语言文案、输入焦点与键盘导航；尚未提交的草稿只在当前选择器对象中保留。

新增组件需声明 `ui.datePicker`，并在对应宿主发布后再公开分发；缺少 capability 的同版本
早期构建也不能视为兼容。已有 `view.monthCalendar` 与其事件结构不变。

### `ui.timePicker` 时间与时间范围

API/schema v2，最低宿主 1.0.6.0，要求 `ui.timePicker` capability。同版本早期构建缺少该 capability 时不可加载；依赖此 API 的社区组件须晚于支持它的宿主发布。

`ui.timePicker(options)` 返回 `view({rowHeight?})`、`handle(event)`、`value()`、`draftValue()`、`validation()` 和 `setValue(value)`。在 setup 或打开面板时创建，在 panel 中返回其 view，在 event 中转发事件。`handle` 返回 nil 表示不属于它；`changed=true` 时读取返回的 `value`。只有校验通过并确认的输入才改变已提交值；取消面板可丢弃整个控制器。

选项：`key`（必需，1–80 字节）、`mode`（single 默认或 range）、`value`（HH:MM，或 `{startTime,endTime}`）、`minTime/maxTime`（默认 00:00/23:59）、`minuteStep`（默认 1，1–30 的整数且整除 60）、`allowClear`（默认 true）、`needConfirm`（默认 true）、`disabled`。使用 24 小时本地墙上时间；不携带日期、时区或夏令时语义，不自动将逆序解释为跨午夜。范围两端包含边界，结束不得早于开始；小时/分钟下拉与手输共用校验。`setValue` 失败保留原值并返回 false/error。清空范围返回两个空字符串。

### `ui.durationPicker` 时长选择器

API v2 新增 capability `ui.durationPicker`，与 `ui.timePicker` 的一天内时刻语义独立。
使用宿主本地化的小时、分钟、秒三行纵向输入，每行依次为单位标签、数值框、留有间距的减号／加号步进器。复用已有输入、焦点、步进和无障碍路径。三个字段总高为 3.9 行，容器还须预留错误和确认按钮空间。
需要 `view.inputControls`、`view.theme.tokens`、`view.pointer.events`。不改变既有接口或 API/schema 版本。

`ui.durationPicker({key, value?, minSeconds?, maxSeconds?, needConfirm?, disabled?, readOnly?})`
在 setup 或打开面板的事件中创建，不能在 view 回调内反复重建。`key` 长度 1–80 字节，
不同控制器应使用互不冲突的 key；内部事件使用 `key:hours/minutes/seconds/confirm`。
`value` 和边界都以**整数总秒数**表示，边界包含端点，默认 `0..359999`（99:59:59）。
初值默认等于最小值；非法参数或初值抛出错误。分钟和秒字段范围为 0–59，小时为 0–99，
直接输入不会把 60 秒静默转换或把超范围值静默截断。每列提供减号／加号按钮；悬停数值框滚轮每 120 delta 调整一单位，不足一格按字段累积。步进仅在本字段范围内停止，不跨字段进位；`setValue` 清空滚轮余量。禁用和只读状态同样禁止按钮与滚轮修改。

返回控制器：

- `view({rowHeight?})`：返回可用于 panel、dialog 或 desktop 的宿主声明式树；默认行高来自
  `ui.metrics().layoutRowHeight`，自定义行高须为 `(0,512]` 内的有限值。
- `handle(event)`：转发事件，非本控制器事件返回 nil；已处理事件返回
  `{handled=true, changed=false|true, value?}`。仅有效提交返回总秒数 `value`，即使值未变化。
- `value()`：最后提交的总秒数。默认显示确认按钮，确认或输入框 Enter 提交。
  `needConfirm=false` 隐藏内部确认按钮，每次有效编辑立即提交。
- `draftValue()`：草稿总秒数；字段无效时返回 nil，字段有效但总值越界时仍可能返回越界值，
  所以消费草稿前必须检查 `validation()`。
- `validation()`：有效时返回 nil，否则返回宿主本地化错误；错误输入不会提交先前的值。
- `setValue(seconds)`：更新草稿和已提交值；非法值返回 `false,error` 且保留原状态。

`disabled` 和 `readOnly` 阻止用户编辑与提交；`setValue` 仍允许调用方程序化更新。
取消面板时可丢弃整个控制器，下次打开从持久值创建。不要把 `value()` 的旧有效值当作当前
无效草稿的确认结果。带自定义“开始”按钮的面板可以使用 `needConfirm=false`，点击开始时
检查 `validation()`，再读取 `draftValue()`。

```lua
-- panel-open event
model.duration = ui.durationPicker({key="duration", value=300,
    minSeconds=1, maxSeconds=359999, needConfirm=false})
-- panel callback: include model.duration:view() in the children
-- event callback: forward model.duration:handle(event), then invalidate
-- start action
if not model.duration:validation() then
    local milliseconds = model.duration:draftValue() * 1000
end
```

兼容与发布：此接口进入 1.0.6.0 开发版本；同版本早期构建不一定提供它，不能仅检查版本号。
必须声明并探测 capability。官方计时器将其声明为 optional，并在缺少时回退到原有分钟／分:秒
文本输入。因此组件在旧宿主和同版本早期构建仍可运行。若其他组件将它声明为 required，
则必须等支持该接口的宿主发布后再发布组件；缺少 capability 时宿主应拒绝加载。


## Desktop file and folder drops

Probe and require `interaction.fileDrop` before binding `events.fileDrop = { id = "import" }`
on a desktop view node. The component must already have `filesystem.userSelected.read`.
The enabled, clipped node becomes a file-drop zone; non-drop child controls do not hide it.
The current implementation supports standalone desktop components, local files/folders from
Explorer via synchronous CF_HDROP, and native desktop file-item drags. Require the additional
`interaction.fileDrop.async` feature for Explorer sources with enabled IDataObjectAsyncCapability.
The host probes their CF_HDROP format without rendering data during hover, captures the original
widget/runtime/action on Drop, then reads the marshaled source on the existing STA read queue.
It does not accept virtual-file-only payloads, URLs, or panel/dialog/popover drops.

The event has `kind = "action"`, `action = "fileDrop"`, the binding `id`/`value`, `targetKey`,
`surface = "desktop"`, `source = "host.drop"`, `trustedGesture = true`, and `items`.
Each item contains an opaque `handle`, basename `name`, `kind = "file" | "folder"`, and
`access = "read"`. Paths are never sent to Lua. At most 128 top-level selections are accepted;
existing handle-store quotas still apply. Duplicates reuse references. Permission and target
validity are checked again at delivery. Delayed delivery follows the original stable target;
unrelated redraws or movement do not redirect it. Removal, runtime replacement, a disabled target,
or changed action ID/value rejects the pending delivery. Failed grant batches or failed Lua delivery revoke
only newly created grants. A successful callback owns the delivered handles and must release
ones it does not retain through `filesystem.release`.

Drops report COPY semantics and preserve the original files, folders and desktop placement.
This transfers read references, not file ownership or bytes. Folder expansion is a component
choice: use `filesystem.list` with child grants for a fixed snapshot, release unused child
grants and the directory grant after saving; keep a directory grant with names-only listing
for an explicitly chosen binding mode. Do not claim real drag acceptance based only on the
cursor, hit-test, grant helper or automated component tests.

Existing components without this binding keep their behavior. API version remains 2; a
version number alone does not establish support in early 1.0.6.0 builds. Release the host
capability before dependent community widgets; unsupported hosts reject required features.


### Calendar display annotations (`calendar.annotations`)

Optional API v2 feature added in the 1.0.7.0 development line. Detect with
`widget.hasFeature("calendar.annotations")`; the version number alone does not
identify early builds that lack it. Existing `dateInfo/addDays/selectDate` keep
their Gregorian meaning. No new permission, apiVersion or minimum host version
is required when a component supports the Gregorian fallback.

- `calendar.preferences()` returns `enabled` and `calendar`. Preferences are owned
  by the host's Calendar & agenda page, not component storage.
- `calendar.displayOptions()` returns a `calendars` array of `{id,label}`.
- `calendar.annotations(fromDate,toDate)` returns an inclusive array, at most 62
  Gregorian civil dates; invalid/reversed/oversized ranges return nil. Entries have
  `date`, `secondary`, `fullDate`, ICU `year` (extended year), `month` (native index
  plus one, not an ordinal across leap months), `day`, `era`, `leapMonth` and
  `calendarAvailable`. Conversion uses UTC noon and installed Windows ICU data.
- Lifecycle event `{kind="calendar.preferences"}` tells declaring components to
  invalidate cached annotations. Language changes use `environment`. Read current
  preferences on first load as well. Names follow the effective UI language.

For the Chinese calendar, `secondary` uses traditional Chinese day notation
(初二, 廿一, etc.); day one shows the month name, including any leap-month prefix.
`fullDate` retains the complete ICU-localized date. Numeric fields are unchanged.

Holiday display was removed during 1.0.7.0 development. No holiday dataset,
region setting, provider or network request remains. For compatibility with
earlier components, preferences still return `holidaysEnabled=false`, `region=""`,
`holidayFirstYear=0`, `holidayLastYear=0`; displayOptions returns `regions={}`;
annotations retain `holidays={}` and `holidaysAvailable=false`. These legacy
fields cannot enable holiday display and must not be treated as data coverage.
Old stored holiday choices are ignored. The built-in month-calendar consumes
only secondary dates. Disabling annotations never changes events.

`glass-transparent` uses light/white content (`contentTheme=0`), neutral low-opacity tint,
blur and edge reflections. Use the tool bundled with a supporting host; older
tools reject this appearance. Lua API and schema versions remain unchanged.


## Steam 组件联机（`multiplayer.room`）

Lua API v2 组件可声明 `multiplayer.session`、`multiplayer.room` 和 `multiplayer.steam` 权限。
用 `widget.hasFeature("multiplayer.room")` 判断共享房间契约，用
`widget.hasPermission("multiplayer.steam")` 判断授权。最低宿主版本为支持该 feature 的
1.0.14.0。同版本早期构建缺少 `multiplayer.room`。先发布宿主与 Bridge，再发布依赖组件。

在「常规 → 高级功能 → Steam 联机」显示房间卡片，再从卡片管理 Steam 私密双人房。
卡片显示且「在 Steam 显示运行状态」开启时，宿主会在空闲时自动加入经校验的好友邀请。
关闭运行状态时，可从卡片创建房间，或在 Steam 邀请中点「加入」直接进房。房间结束后，
宿主关闭联机会话，空闲期间由 Steam 客户端显示新邀请。
房间在组件卸载后继续存在。
同一房间的消息按组件 UUID、包来源和版本分开，每个组件在本机只选一个已授权实例参与。
双方可在进房前后添加组件，预览使用单机状态。

| 任务 | 参数及效果 |
| --- | --- |
| `multiplayer.send` | `{text=...}`，发送 1–1024 字节 UTF-8 文本，拒绝 NUL |
| `multiplayer.openSettings` | 无参数，从可信用户手势打开联机设置。卡片隐藏时定位到显示按钮；高级功能尚未解锁时定位到解锁入口。 |
| `multiplayer.activate` | 无参数，从可信用户手势选择当前实例参与已连接的房间。需要 `multiplayer.steam` 授权。 |
| `multiplayer.deactivate` | 无参数，从可信用户手势让当前实例退出联机，保留宿主房间。 |

`multiplayer.openSettings` 使用可选能力 `multiplayer.room.settings`，沿用 API v2。
调用前通过 `widget.hasFeature("multiplayer.room.settings")` 探测，旧宿主可隐藏该入口。
打开设置不需要 Steam 消息权限，也不会修改卡片显隐或房间状态。

声明可选能力 `multiplayer.room.participation` 可让同一台机器上的玩家选择参与实例。
该能力沿用 API v2。旧宿主可继续提供本地功能。
房间连通后未选择的实例收到 `roomReady`。本机已有同渠道实例参与时，其他实例收到
`busy`。选中后收到 `waitingPeer`，双方都选中相同包渠道后收到 `connected`。
退出、撤销权限或卸载会结束该实例的联机参与。未声明选择能力的组件沿用自动分配。

`task.complete.value.accepted` 表示 Steam 接受发送。需要应用层确认时，由组件实现确认或
重新同步。整间房每个方向每秒最多 8 条。旧的 `create`、`listen`、`invite`、`join` 和
`leave` 任务继续识别可信用户手势，会打开房间设置并返回 `hostManaged`。好友选择和 Steam
身份由宿主处理。

- `multiplayer.state` 的 `state` 可能是 `unavailable`、`locked`、`idle`、`listening`、
  `invited`、`connecting`、`waiting`、`roomReady`、`waitingPeer`、`connected` 或 `busy`。
  `host` 表示已进入联机的当前实例是否是房主。
  共享房间由宿主接收邀请，组件收到 `connected` 即可收发。离开此状态时清理未确认的游戏操作。
- `multiplayer.message` 的 `text` 是对方发来的文本，`fromHost` 表示发送者是当前房主。
  把消息作为不可信游戏数据解析，房主校验行动、回合和版本。双方均在房间中时才收发。

Steam 断线、账号变化或任一玩家退出会结束房间。组件撤权或卸载时立即退出其消息通道。

## Native EXE helpers (feature `task.native.request`)

This additive API retains `apiVersion: 2`. A component using it must declare
`task.native.request` or `task.native.watch` in `requiredFeatures` and `native.execute` in either
`permissions` or `optionalPermissions`. Older hosts reject the required feature
or the executable package. Publish a supporting host before publishing components
that require it; the application version alone does not identify support.

Lua keeps its existing sandbox. Native code runs only in a declared package EXE,
with the current Windows user's permissions. The host never loads component DLLs
or runs shell commands/scripts. Package DLLs and undeclared EXEs remain forbidden;
use a self-contained EXE or an already-installed system runtime. This feature is
not a security sandbox for the approved EXE and does not grant administrator rights.

Declare one to four helpers in the manifest's `nativeHelpers` object:

```json
"nativeHelpers": {
  "battery": {
    "path": "bin/battery-helper.exe",
    "sha256": "<64 lowercase hexadecimal characters from the actual EXE>",
    "purposeKey": "native.purpose",
    "operationsKey": "native.operations",
    "reasonKey": "native.reason",
    "deniedKey": "native.denied"
  }
}
```

All four keys must have nonempty translations (at most 4096 UTF-8 bytes each)
in every declared component locale, including an English `en-US` or `en`
fallback. Explain the purpose, actual operations, why host APIs are insufficient,
and behavior after refusal. The host resolves them through component localization
and separately shows its own localized full-trust warning, executable paths and
SHA-256 values. Declared purpose is not an enforced restriction on the EXE.

Users grant access in the host permission editor. Granting `native.execute`
requires a separate unchecked acknowledgment and a 10-second delay starting when
the dialog opens. A package subscription or development override does not approve
native execution. Authorization is bound to the package source, permissions and
validated contents of every package file. The host revalidates this reviewed
identity when the user submits approval; changed content or source is rejected.
Same-version content changes invalidate it. Executable hashes are checked again before launch; `native.request` holds the image open
against modification/deletion for its managed invocation. Revocation cannot undo
past file, network or device operations.

```lua
local taskId, err = task.start("native.request", {
    helper = "battery",
    operation = "read",
    payload = "{}",
    timeoutMs = 15000,
})
```

Each task creates one process and handles one request. Helper IDs contain 1-64
lowercase ASCII letters, digits, `_` or `-`, starting with a letter. Operation
names accept 1-64 ASCII letters, digits, `.`, `_`, or `-`. `payload` is a JSON object
string, at most 8192 bytes; pretty-printed whitespace is compacted. `timeoutMs`
is an integer from 1000 to 60000 (default 15000). One request per component
instance and at most eight managed requests across the engine can run concurrently.
Preview, dry loading, lint, quality checks and author tests never launch helpers;
preview execution completes with `previewUnavailable`.

The host starts the exact declared EXE with the sole fixed argument
`--snowdesktop-native-v1`. Communication uses private inherited stdin/stdout pipe
handles. No network listener is created. stdout is reserved for UTF-8 JSON Lines;
flush every frame. stderr is drained separately, capped at 16 KiB and not exposed
to Lua or automatically logged. The child inherits only the three standard pipe
handles, not other host handles. The EXE must not request elevation.

The helper's language entry point must inspect its real process arguments; a
wrapper or a second process must forward them explicitly. The host still sends
hello first. If the fixed argument is present but hello is absent, exit instead
of falling back to human-readable stdout. Direct manual/debug launches may use a
separate mode. Do not change the protocol contract to work around a missing
argument without checking the entry point and any wrapper/relaunch logic.

#### Explicit UTF-8 output

**Every stdout frame must be UTF-8 bytes. Do not rely on the system code page,
console settings or the process which launches the helper.** Console output code
page settings alone do not configure the encoding of a redirected pipe. A Python
parent's `PYTHONIOENCODING` does not configure a managed child's `Console.Out`.
Use one writer, append one LF, and flush every complete JSON frame. Diagnostics
belong on stderr or in a file outside the package; never mix them into stdout.

For .NET Framework 4, write encoded bytes to the standard output stream:

```csharp
Stream output = Console.OpenStandardOutput();
byte[] bytes = new UTF8Encoding(false).GetBytes(jsonLine + "\n");
output.Write(bytes, 0, bytes.Length);
output.Flush();
```

For Python 3, bypass text-stream defaults:

```python
sys.stdout.buffer.write((json.dumps(frame, ensure_ascii=False) + "\n").encode("utf-8"))
sys.stdout.buffer.flush()
```

For Windows C/C++, pass an already UTF-8 encoded buffer to `WriteFile` on
`GetStdHandle(STD_OUTPUT_HANDLE)` and handle partial writes. Do not assume
`SetConsoleOutputCP` converts pipe bytes. Node can use
`process.stdout.write(Buffer.from(JSON.stringify(frame) + "\n", "utf8"))`;
Go can use `json.NewEncoder(os.Stdout).Encode(frame)` and check the returned error.
If either uses additional buffering, flush it after each frame. Encoding does not
make invalid JSON, mixed logging, interleaved writers or missing LF framing valid.

Protocol v1 exchange (each object occupies one line):

```json
{"version":1,"kind":"hello","protocol":"snowdesktop-native"}
```

The host sends hello first; the helper replies with the same object within three
seconds, also respecting the request deadline. The host then sends:

```json
{"version":1,"kind":"request","id":"1","operation":"read","payload":{}}
```

The helper may emit events, followed by exactly one final result or error:

```json
{"version":1,"kind":"event","id":"1","value":{"status":"reading"}}
{"version":1,"kind":"result","id":"1","value":{"percent":73,"charging":false}}
```

```json
{"version":1,"kind":"error","id":"1","code":"deviceUnavailable"}
```

Each frame is limited to 16 KiB, JSON depth to 16, JSON nodes to 2048, stdout to
256 KiB and events to 16 per request. All response/event IDs must be `"1"`.
Protocol versions and message kinds are checked; arbitrary commands from the
helper are never interpreted by the host.

Events arrive as `event.kind == "native.event"` with `taskId` and decoded `value`.
The final `task.complete` has `task == "native.request"`; successful `value` is the
decoded result JSON. JSON null follows existing Lua nil conversion rules.
Helper error frames currently yield `nativeHelperError` without exposing stderr.
Other stable errors include `nativeLaunchFailed`, `unknownHelper`,
`nativeContentChanged`, `nativeProtocolError`, `nativeOutputLimit`, `nativeExited`,
`nativeTimeout`, `previewUnavailable`, `permissionRevoked`, and `canceled`.

#### Optional native diagnostics (`task.native.diagnostics`)

Supporting hosts add `task.complete.diagnostic` to some failed native tasks:
`{reason, phase, relativePath?}`. Existing `error` codes and successful values are
unchanged. Detect `widget.hasFeature("task.native.diagnostics")`; API version
remains 2. Required users must wait for the supporting host to be published;
early builds including Steam internal-dev Build 26106929 lack this feature.
Components can otherwise keep it optional and fall back to the original error.

| reason | Meaning |
| --- | --- |
| `emptyFrame` / `invalidUtf8` / `invalidJson` | Empty line, invalid UTF-8 bytes or invalid JSON |
| `invalidEnvelope` / `jsonLimit` | Wrong version/object envelope or JSON complexity limit |
| `unexpectedHello` / `unexpectedId` / `unexpectedKind` | Wrong handshake, request ID or message kind |
| `frameTooLarge` | A completed frame exceeded the size budget |
| `helperHashMismatch` | Package validation rejected a helper image/hash |
| `packageValidationFailed` | Package validation failed for another reason |
| `authorizationContentChanged` | Valid package contents no longer match the reviewed authorization |
| `packageChangeDetected` | A directory change notification occurred during a watch; it may be the helper's own log/cache write |
| `packageIdentityChanged` | The watched package directory no longer has the original identity |

`phase` is `validation`, `hello`, `response` or `watch`. `relativePath`, when
available, is the first notification path relative to the package (at most 1024
UTF-8 bytes). It is a hint, not a complete change list or proof of which process
wrote the file. Overflow/identity changes can omit it. No raw stdout/stderr,
payload snippets, tokens or absolute user paths are copied into diagnostics.
Not every failure has metadata; always handle `error` without it.

After a final frame, the host sends `{"version":1,"kind":"stop"}`, allows a brief
cooperative exit, then cleans up the request's Job Object. Cancellation, timeout,
component disposal, permission revocation and host shutdown also clean up managed
processes. The job manages at most eight processes per request and is a lifecycle
mechanism, not an isolation boundary against malicious same-user programs.
A helper crash or protocol failure does not load helper code into the host.

### Resident helpers (`task.native.watch`)

Use `task.start("native.watch", arguments)` for a resident, instance-owned helper.
Its arguments match `native.request`; `timeoutMs` applies to validation, startup,
handshake and the first event/heartbeat. The process then remains alive until the
task is canceled, the component is disposed/disabled/reloaded, consent is revoked,
the package changes, the helper exits, or the host shuts down. Hiding a component
does not itself end the watch. Each watch owns a separate process; it is not shared
between component instances. At most one watch per instance and eight native
tasks across the engine may run. Request and watch tasks have separate per-instance limits.

The protocol and launch argument remain v1. A watch request adds `"stream":true`:

```json
{"version":1,"kind":"request","id":"1","operation":"watch","payload":{},"stream":true}
```

Send `event` frames with the latest readings; do not send `result` after each
reading, because `result`/`error` ends the task. Send an event or this heartbeat
at least once every 30 seconds after the first frame:

```json
{"version":1,"kind":"heartbeat","id":"1"}
```

Heartbeats are consumed by the host. Data still arrives as `native.event`, with
the original watch `taskId`. A stopped or failed watch emits `task.complete`.
There is no automatic restart; the component can offer an explicit retry after
reporting the error. Always retain the returned task ID and use `task.cancel(id)`
to stop a watch before explicitly replacing it. Disposal and host teardown also
stop it without requiring component cleanup code.

The 16 KiB frame, JSON depth/node limits still apply. For watches the byte and
event budgets reset in one-second windows: stdout 256 KiB, stderr 16 KiB, and
32 events/heartbeats. At most 64 undelivered events may be queued for one native
task; excess output ends it with `nativeOutputLimit`. Initial silence uses the
startup timeout; subsequent 30-second silence yields `nativeTimeout`.

The host watches the package directory for writes/renames and checks its path
identity once per second. Changes end the watch with `nativeContentChanged`.
Launch-time image/directory pins are released after process startup so a resident
helper does not retain the host's package-replacement locks. The running Windows
image still follows normal OS file-sharing rules.

**Do not write logs, configuration, caches or temporary files anywhere inside
the component package, including the EXE's directory.** Any such write can end
the watch with `nativeContentChanged` and invalidate authorization. Use a
component-specific directory under `%LOCALAPPDATA%` or the system temporary
directory instead, and avoid recording credentials. For example, managed helpers
can combine `Environment.SpecialFolder.LocalApplicationData`, their own directory
name and a log basename. This rule applies even with development overrides.

After rebuilding an EXE, update its declared SHA-256, finish editing the package,
then synchronize and reauthorize. Development mode does not remove the independent
acknowledgment or 10-second wait; package ID alone is never an execution grant.

On every exit path, including cancellation, the host first sends `stop` and allows
a brief cooperative exit, then terminates any remaining managed processes through
the Job Object. Revoking authorization cannot roll back completed operations.

```lua
-- In setup, once for this component instance (never from view/render):
local watchId, err = task.start("native.watch", {
    helper = "battery", operation = "watch", payload = "{}", timeoutMs = 5000,
})
-- Handle native.event for watchId to update the model without respawning the EXE.
```

Components requiring resident mode must declare `task.native.watch`; an older
host which only supports `task.native.request` must reject that required feature.
Publish the supporting host before distributing such a component. The Lua API
version remains 2. Resident mode was introduced in authoring Skill revision 18;
revision 19 adds protocol diagnostics and the integration guidance above.
