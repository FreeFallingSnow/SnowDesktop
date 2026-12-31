# 组件包与分发

本说明适用于外部组件及其宿主接入，也适用于 Lua 组件包的开发、验证与分发。宿主原生代码、API 和构建工具仍按 [构建与验证](validation.md)，提交措辞按 [Git、Issue 与发布](delivery.md#提交规范)。

## 外部组件与宿主的职责边界

所有以外部组件形式实现或从宿主提取的功能均遵守本节，包括随软件分发的内置组件、官方社区组件和第三方组件。仅修改宿主、公共接口或预览路径时同样适用。

- **组件拥有业务逻辑和界面。** 主视图、栏位内容、详情页、弹窗、菜单、交互动作、设置语义、数据选择和展示规则由组件通过公开接口实现或声明。同一设置的各入口共用组件声明，按实例、位置或屏幕等实际作用范围读写。宿主不得再维护一套选项、默认值或业务开关。
- **宿主提供通用能力。** 宿主负责包管理、权限校验、系统数据采集、订阅调度、实例与可见性、位置管理、存储、输入分发、绘制和合成等公共机制。按公开声明和通用规则执行，不得根据包名、ID、来源、特定字段名或字段组合推断组件业务。不得为内置包开放私有调用、隐式授权或专用回退路径。
- **缺少能力时补齐公开接口。** 将能独立使用的能力拆开，让其他组件在相同权限下自由组合。禁止用专用 API、能力标记或固定数据结构把整页绘制、成套交互或业务决策留在宿主。沿[公共契约与本地化](../../AGENTS.md#公共契约与本地化)同步接口和说明，用组件复现要求的外观与行为。
- **隔离旧版迁移。** 宿主可以在迁移时识别旧标识和字段，转换并保留用户数据。迁移完成后走普通组件路径，禁止借兼容逻辑继续接管日常渲染、交互或设置读写。
- **按调用链验收。** 逐项追踪界面入口、事件、数据和设置读写，检查宿主和组件是否重复实现同一规则。在已有公开能力范围内，改组件的业务选项或布局应只需改组件包，其他包使用同名字段也不会触发专属行为。提取时对照原场景验证显示与交互，发现仍依赖宿主业务特判时，继续拆分后再认定提取完成。

## 来源与验证入口

| 来源 | 源码位置 | 运行来源与用途 |
| --- | --- | --- |
| 内置组件 | `widgets/<slug>/` | 构建输出的 `widgets/<slug>/`，随应用分发 |
| 官方社区组件 | `developer_assets/workshop_widgets/<slug>/` | 目标构建的 `data/widgets/dev/<slug>/`，独立发布 Workshop |
| 供用户实机体验的 Lua 测试组件 | 忽略的任务目录中的组件包 | 交付前用 `scripts/widget-dev.bat <组件包目录> -Configuration <Configuration> -Once` 同步到目标构建的 `data/widgets/dev/<slug>/`，核对 UUID、版本和文件哈希，方便用户从“添加组件”直接选用 |
| 产品 Skill | `widgets/snowdesktop-lua-widget/`、`widgets/snowdesktop-control/` | 随应用分发；分别提供组件开发与对外控制能力，不作为临时文件删除 |

- 仅改组件包及其素材和说明、未改宿主原生代码/公共 API/CMake/共享构建脚本时，复用 `snowwidget lint`、组件测试、包校验和打包等入口，无需宿主构建或宿主全量。记录实际命令和结果；越出边界重新选检查。
- 修改内置或官方社区组件的 Lua、manifest 或本地化后，必须实际运行 [`localization_contract`](../../tests/localization/README.md)，检查语言集合、键引用、译文及硬编码文案。独立社区组件任务仍须完成此项；组件 lint、quality 或包校验不能替代。测试程序及依赖匹配当前源码时直接补验，需要重编时按[构建与验证](validation.md)取得执行权并只构建相关目标。
- 用户明确要求编译、任务越出纯包范围或需验证内置/开发来源切换时，运行标准 `scripts/build.bat`。独立候选构建不提前退出宿主或重启 Explorer，交付运行文件后再同步开发来源。
- 组件开发 Skill 的加载条件见 [根规则](../../AGENTS.md#公共契约与本地化)。
- 官方社区组件的特殊流程，包括独立任务范围、仓库来源目录、dev 同步和仓库验证要求，只维护于仓库规则，不写入随软件分发的产品 Skill；产品 Skill 只保留面向普通组件作者的通用开发与发布要求。

## 宿主能力依赖

- 内置组件与宿主同版交付。直接使用本版接口，把所需能力列入 `requiredFeatures`。移除面向旧宿主的 `widget.hasFeature` 探测、函数存在性检查、替代绘制及功能裁剪。新增能力与使用它的内置组件一起验证。
- 官方社区组件同样声明必需能力，按实际依赖设置 `minHostVersion`。先发布提供全部能力的宿主，再更新 Steam 创意工坊组件。同版本的早期构建也须通过必需能力检查。核对候选包无法激活时保留可用的已装版本。桌面上已能识别但缺少必需能力的实例由宿主提示更新，详情列出缺少的能力。
- 保留权限、数据可用性、设备支持、网络错误、用户偏好、减少动态效果和预览状态的处理。检查声明与实际使用的接口对应，移除已废弃的声明、分支、文案和仅用于验证旧宿主回退的断言。
- 以上规则适用于仓库维护的内置和官方社区组件。保留第三方组件使用 `optionalFeatures` 和 `widget.hasFeature` 的现有行为。

## 独立社区组件任务

- 修改范围仅限 `developer_assets/workshop_widgets/` 的官方社区组件包、素材和说明，且不修改宿主原生代码、宿主公共 API、CMake 或共享构建脚本时，按[根规则](../../AGENTS.md#任务与协作)登记为 `independent`，记录组件改动、检查、同步及本地提交；直接开发、检查、预览和打包，不加入宿主构建屏障。
- 旧任务已经加入宿主批次时，按[宿主参与与独立任务](../../scripts/README.md#宿主参与与独立任务)停止自身等待、撤回可撤回的自身编辑登记后切换范围，保留 Task、源码、验证记录及其他任务登记。
- 需要修改宿主或共享构建设施时，在操作前改为 `host` 并取得相应编辑权。开发来源同步、权限、用户数据保护及发布授权仍按本说明执行；仅操作目标组件的 dev 来源不要求参加宿主编辑屏障。

## 内置组件同步

内置组件从构建输出的 `widgets/<slug>/` 加载。交付桌面实测前二选一：

1. 标准 `scripts/build.bat` 自动复制到 `.build/<Configuration>/widgets/<slug>/`。
2. 仅本轮验证手动临时同步到上述精确目录。先核对源/目标绝对路径、slug、manifest UUID，只覆盖该组件；不改 `data/`、其他输出或整个 `.build`。同步后核对文件哈希，按需刷新/重启并确认加载目标构建的内置来源。

同步按实际执行方式记录，内置来源使用上述输出目录。

  > 例如，手动复制后记录“组件已临时同步，宿主未重新编译”；`widget-dev.bat` 用于下一节的开发来源。

## 官方社区组件与 Workshop

- 社区源码不放 `widgets/`、不随应用发行；仅用户明确要求提升为内置时迁入并同步内置契约检查。
- 官方社区组件每轮开发完成并通过必要检查后，交付回复前必须同步到目标构建的 `data/widgets/dev/<slug>/`；此步骤同时适用于源码、manifest、本地化和预览图更新。先确认目标 `.build/<Configuration>/SnowDesktop.exe` 由当前源码标准构建，再运行：

  ```bat
  scripts/widget-dev.bat developer_assets/workshop_widgets/<slug> -Configuration <Configuration> -Once
  ```

  镜像到该构建 `data/widgets/dev/<slug>/`。同步后核对源与 dev 包的 manifest UUID、版本及全部文件哈希，交付记录目标构建、dev 目录和同步结果；同步受阻时记录具体阻断和下一步，保持待交付状态。新候选、来源切换或尚未发现目录时，打开组件设置/“添加组件”菜单重扫；旧宿主不支持入口刷新才加 `-RestartHost`。新发现且通过校验的 UUID 默认激活开发来源，保留已保存停用决定及旧注册表现有选择。核对当前来源与权限，再完成交互验收。
- 修改已发布社区组件的随包内容时，在同一改动中提升 `widget.json` 的 `version`。按包 UUID 核对 Workshop 已发布版本，确保待发版本按 SemVer 严格递增。适用于 Lua、manifest、本地化、随包素材和说明；仅编辑 Workshop 页面字段时沿用组件版本。编制发布计划时复核 UUID、版本和包哈希，并按[组件 Skill 的发布校验](../../widgets/snowdesktop-lua-widget/references/workshop-publishing.md#plan-a-package-publication)验证升级。
- Workshop 发布或更新前先同步 dev 目录；Workshop Manager 项目与 CLI `--source` 均绑定该目录，显式传同构建 `--data-directory`。由 dev 目录生成计划，核对包版本、哈希、预览及现有 PublishedFileId。
- 曾误绑源码时，把原 PublishedFileId、发布版本、哈希、时间、偏好迁移到 dev 项目，移除重复源码登记；保留 UUID 和工坊条目，不重建条目。
- 来源切换交付分别核对错误的 `widgets/<slug>` 不存在、目标 `data/widgets/dev/<slug>` 存在、“开发中”入口可见。

## 旧内置输出的精确处理

- CMake 的 `copy_directory` 不删除已无源码对应项的旧子目录。仓库 `widgets/<slug>/` 已不存在、输出仍存在时，核对绝对路径与 UUID，只移走或删除该精确生成子目录，再标准构建、重启刷新来源。
- 错误源码仍存在时，先在版本分支独立提交删除源码，再整理输出。不清整个 `.build`；不删除或手工编辑 `data/widgets/packages.json`，不删 `installed/`、`dev-disabled/`、组件存储、布局等用户状态。
- 需证据时优先把精确旧目录移到 `.codex-probes/`，确认新来源正常后由用户决定清除。

## 官方社区封面

- manifest 预览名统一 `workshop-preview.png`。背景使用 `developer_assets/workshop_widgets/community-preview-background.png`，它是商店源 `SnowDesktop_SteamAssets/source/key_art_portrait.png` 的标准副本。
- 不用 `page_bg_raw.jpg`、系统壁纸、已叠组件内容的成品或另选单独背景。按真实跨度生成 512×512 并目检后写入 manifest、打包：

  ```text
  snowwidget preview ... --appearance glass-light --background developer_assets/workshop_widgets/community-preview-background.png --canvas-size 512 --padding 48
  ```

- 源美术更新时先从上述商店源同步标准副本，再重生成全部官方社区封面。
