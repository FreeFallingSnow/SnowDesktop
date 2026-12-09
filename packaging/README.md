# SnowDesktop 统一发布流程

`scripts\release.bat` 是人工发布入口。它打开一个无需额外依赖的
PowerShell TUI，集中显示当前版本、源码分支、工作区和发行包状态，并提供以下动作：

1. 使用仓库标准入口 `scripts\build.bat` 构建 Release；
2. 生成携带版、MSIX、调试符号和 Partner Center 上传包；
3. 将 `release/vA.B.C.0` 压缩合并到本地 `main` 并创建本地标签；
4. 在人工测试本地 `main` 后，推送源码仓库的 `main` 与版本标签；
5. 可选在 [SnowDesktop 主仓库](https://github.com/FreeFallingSnow/SnowDesktop) 创建 GitHub Release 并上传公开附件。

本地压缩合并与远程发布是两个独立步骤。选择远程动作时必须再次输入当前
版本号，避免跳过本地检查。

## Agent/CLI 入口

`scripts\release.bat` 无参数时进入 TUI，带命令时使用同一个
`scripts/release_manager.ps1` 引擎进入 CLI。CLI 不会等待按键，适合
Agent、CI 或其他自动化调用：

```bat
scripts\release.bat status
scripts\release.bat status -Json
scripts\release.bat package
scripts\release.bat package-steam
scripts\release.bat steam-preview
scripts\release.bat steam-upload-public -Yes `
  -ConfirmVersion 1.0.0.0 -ConfirmPublicBranch public
scripts\release.bat prepare
scripts\release.bat open
```

`prepare` 与 `package` 默认构建并生成发行包，也可用 `-ArtifactRun <runId>` 选取已保存的运行文件，
不创建提交或推送。发布流程不再读取、
同步或推送本地 `release\` 目录，也不依赖该目录存在。

旧 `sync-release` 命令已移除；调用方应删除同步步骤。`status -Json` 不再返回
`ReleaseExists`、`ReleaseBranch`、`ReleaseStatus`、`ReleaseDirty` 和 `ReleaseOrigin`；
发布状态改为记录 `sourceRepositoryPublishedAt`。已有状态文件中的旧字段仅作为历史记录保留。

发布 TUI 与 CLI 使用冻结候选目录构建，或通过 `-ArtifactRun` 读取已保存的运行文件；
无需为打包提前关闭 SnowDesktop 或重启 Explorer。原检出的应用及 Hook 占用不阻断候选编译与打包。
`-ReloadShell` 仅保留为兼容参数，不是 `package` 或 `prepare` 的前置步骤，不应据此要求用户退出软件。
协作构建成功后更新本检出运行文件的激活流程另见[脚本说明](../scripts/README.md)，与发行打包分开。

会改变源码 Git 历史或远程状态的命令必须显式确认版本：

```bat
scripts\release.bat squash -Message "v1.0.0.0 - 更新说明" ^
  -Yes -ConfirmVersion 1.0.0.0

scripts\release.bat publish -Yes -ConfirmVersion 1.0.0.0

scripts\release.bat github-release -Yes -ConfirmVersion 1.0.0.0

scripts\release.bat steam-upload-dev -Yes `
  -ConfirmVersion 1.0.0.0 -ConfirmPrivateBranch internal-dev

scripts\release.bat steam-upload-public -Yes `
  -ConfirmVersion 1.0.0.0 -ConfirmPublicBranch public
```

`squash` 只执行本地压缩合并和本地标签创建。`publish` 仅适用于已经测试过的
本地 `main`，它只推送官方源码仓库的 `main` 和当前版本标签。

`github-release` 优先使用已安装并登录的 GitHub CLI (`gh`)；没有 `gh` 时也
可使用环境变量 `GITHUB_TOKEN` 调用 GitHub API。不要把令牌写进参数、脚本或
仓库。Agent 还可以在外层通过已授权且支持 Release API 的 GitHub 连接器完成
同一动作。GitHub Release 标题仅使用 `version.json` 的原始版本号，例如
`1.0.6.0`；Git 标签仍为 `v1.0.6.0`，版本 Commit 保留双语摘要。

默认公开附件只有便携版 ZIP 和对应的 `SHA256SUMS.txt`。未签名 MSIX、本地
自签名测试 MSIX、Partner Center 专用的 `.msixupload` 和 `.appxsym` 留在本地；
签名成功或元数据中的 `signed` 标记不会使 MSIX 自动成为公开附件。
发布入口将公开校验清单单独写入 `artifacts\vA.B.C.D\github-release\SHA256SUMS.txt`，
只列实际上传的发行文件，并保留版本根目录的完整校验清单。发布后核对线上标题、
附件和哈希；用户已手动修正线上内容时只读核对，不覆盖修改或补回已移除的附件。

## SteamPipe 分支发布

从冻结源码或保存的候选运行文件生成 Steam 包时，使用 `package_steam.ps1 -SkipBuild`
并显式指定原仓库的 `-ArtifactRepositoryRoot`；可用 `-BuildOutputDirectory` 指向对应
构建目录或保存的运行文件目录。版本、源码资产和 Steam 身份仍读取脚本所属的源码副本，
载荷与 ZIP 则统一写入原仓库 `artifacts/vA.B.C.D/`。`-OutputDirectory` 只能选择该版本
目录内的载荷暂存子目录，ZIP 与 `.sha256` 保留在同一个版本根目录。

```powershell
& '<冻结源码>\scripts\package_steam.ps1' -SkipBuild `
  -BuildOutputDirectory '<候选运行文件目录>' `
  -ArtifactRepositoryRoot 'D:\Code\Other\SnowDesktop' `
  -OutputDirectory 'D:\Code\Other\SnowDesktop\artifacts\v1.0.12.0\steam-frozen'
```

冻结源码中省略发行根、输入输出目录重叠、输出越过版本目录或经过重解析点时，脚本在
写入之前拒绝执行。普通检出中的 `scripts\release.bat package-steam` 用法不变。

Steam App/Depot 身份保存在 `packaging\steam-identity.json`。SteamPipe 私有开发分支
和公开发布分支都显式保存在 `packaging\steam-pipe.json`。私有分支必须先在 Steamworks
后台创建并设置密码，而且仍会拒绝 `default`、`public`、`release`、`live` 等公开名称；
公开发布分支必须精确命名为 `public`，只能通过独立的 `steam-upload-public` 动作更新。

本机配置只使用进程环境变量，不写入仓库：

```powershell
$env:SNOWDESKTOP_STEAMCMD_PATH = "D:\Steamworks SDK\tools\ContentBuilder\builder\steamcmd.exe"
$env:SNOWDESKTOP_STEAM_BUILD_ACCOUNT = "snowdesktop_build"
& $env:SNOWDESKTOP_STEAMCMD_PATH +login $env:SNOWDESKTOP_STEAM_BUILD_ACCOUNT +quit
```

最后一条命令用于首次人工登录和 Steam Guard 验证。后续 `steam-preview`、
`steam-upload-dev` 与 `steam-upload-public` 只使用 SteamCMD 自身缓存的凭据，并通过
`@NoPromptForPassword` 禁止自动化提示密码。脚本没有密码、Steam Guard 代码、分支密码
参数，也不会把这些材料写入日志或 VDF。建议构建账号只授予 `Edit App Metadata` 和
`Publish App Changes To Steam` 所需权限，并确认其 Dev Comp 包含 Windows depot。

`steam-preview` 会重新生成 Steam 包，写出带 `Preview "1"` 的 app build VDF 后交给
SteamCMD 校验；调用前还会按包清单逐项复核文件大小与 SHA-256。它不会上传内容或修改
分支。`steam-upload-dev` 和 `steam-upload-public` 同样重新打包，但分别要求
`-Yes`、当前四段版本号和对应配置分支名三项完全匹配，随后只向目标分支上传并
`SetLive`。开发动作不能生成公开分支 VDF，公开动作也只接受精确的 `public`。
所有 VDF、SteamPipe 缓存及日志都保存在当前版本的
`artifacts\vA.B.C.0\steampipe\`，与 `steam\` 载荷目录分离，重新打包不会清掉上传缓存。

## Steam 运行目录与数据

Steam depot 只管理稳定的 `SnowDesktopLauncher.exe`、`SnowDesktop.steam.json` 和
`distribution\`。Steam 启动项及用户自行创建的快捷方式都应指向稳定 launcher；launcher
校验 manifest 中每个文件的大小和 SHA-256，将完整版本复制到
`.snowdesktop\runtime\<build-id>` 后再原子切换当前指针。实际主程序只从这一不可变 runtime
运行，因此 Steam 更新 `distribution` 时不会覆盖正在占用的 EXE/DLL；新分发不完整时继续
启动上一个完整 runtime。

唯一用户数据目录固定为 Steam 安装根的 `data\`，不复制进 distribution 或版本化 runtime。
`.snowdesktop\` 只保存 runtime、切换状态、锁和本地开发副本，全部仍位于 Steam 安装目录内。
携带版没有 Steam sidecar，继续使用 `exe\data`；MSIX 仍只按 Windows 包身份使用
`LocalState\data`，两者不读取上述 Steam 状态。

## 每版本目录

`version.json` 是唯一版本来源。所有发行文件和过程文档统一写入：

```text
artifacts\
└─ v1.0.0.0\
   ├─ SnowDesktop-portable-x64-1.0.0.0.zip
   ├─ SnowDesktop-Store-x64-1.0.0.0.msix
   ├─ SnowDesktop-Store-x64-1.0.0.0.appxsym
   ├─ SnowDesktop-Store-x64-1.0.0.0.msixupload
   ├─ SHA256SUMS.txt
   ├─ package-info.json
   ├─ release-summary.md
   ├─ release-notes.md
   ├─ release-state.json
   └─ logs\
```

`release-notes.md` 首次打包时生成模板，后续重新打包不会覆盖人工填写的内容。
其他摘要、哈希和状态文件由脚本更新。临时打包目录会在成功后自动删除。

只需要生成安装包时，使用 `scripts\release.bat package`。底层实现位于
`scripts\package_release.ps1`，通常无需直接调用。

## 包内容与运行模式

携带版和 MSIX 使用同一份 `SnowDesktop.exe` 与运行时载荷。程序在运行时检查包身份：

- 携带版将数据写入 `exe\data`；
- MSIX 将数据写入 `LocalState\data`；
- 两种部署统一通过当前用户的 `\SnowDesktop\Startup` 登录计划任务管理自启，
  同一时间只允许其中一个部署成为任务目标；1.0.4.0 仍保留旧 MSIX
  `StartupTask` 清单声明作为一次性迁移输入，迁移后会禁用它并删除旧携带版
  Run/StartupApproved 值；
- 携带版直接使用程序目录的 `widgets`；
- MSIX 将内置组件复制到可写的 `LocalState\data\widgets`。

主程序使用 Microsoft Windows App SDK 2.4.0 自包含部署。MSBuild 会在
`.build\Release\SnowDesktop.deployment.json` 中记录构建实际选择的运行时 DLL、
PRI、XBF、WinMD、资源文件、哈希及官方 `package.appxfragment`；携带版、MSIX
和 Steam 包都只按这份清单逐项复制，不会通配复制构建目录。打包会拒绝绝对路径、
路径穿越、大小写冲突、缺失文件及哈希不一致。MSIX 还会把清单列出的官方
activatable-class 扩展合并进 `AppxManifest.xml`，因此目标机器无需预装 Windows
App SDK Runtime。清单中来源为 Windows App SDK、Windows ML 和 WebView2 的运行时
DLL、PRI、WinMD、XAML 资源及语言卫星文件统一放在 `SnowDesktop.Runtime` 私有程序集
目录；SnowDesktop 自带的任务栏/壁纸 Hook 与 32 位注入器也放在该目录。主程序的 XBF、
PRI、WinMD 与应用资源仍保留在包根目录。打包脚本会将主程序内嵌
WinRT 激活清单迁移到私有程序集清单，并同步重写 MSIX activatable-class 路径。
Windows App SDK 与 C++/WinRT 的许可和 NOTICE 也由同一清单
复制到载荷的 `licenses` 目录。Windows App SDK ML 以独立的 MSBuild 项提供
Machine Learning、ONNX Runtime 和 DirectML DLL；清单会显式收集这三个文件及其许可和
NOTICE，避免仅复制主 Windows App SDK 项时遗漏。WebView2 WinRT Core DLL 与 WinMD 也
来自独立的 NuGet 项，并以同样方式连同许可和 NOTICE 纳入清单。携带版和 MSIX 包含
`snowwidget.exe`。便携版和 MSIX 安装版不携带 Steam 桥、Steam API DLL、桥的附带文件
或创意工坊管理器，打包时会递归检查桥文件。只有 Steam 包包含 Steam 桥、创意工坊管理器
和完整发布工具。所有载荷都会校验
Agent Skill 内嵌 CLI 与独立 CLI 完全一致。

任务栏 Hook 通过 XAML Diagnostics TAP 接入 Explorer。该接口没有对应的进程级关闭 API，
因此 Hook 模块可能一直映射到 Explorer 重启为止。SnowDesktop 不再直接注入构建或发行目录
里的 DLL，而是先复制到 SnowDesktop 数据目录的 `ShellHook\` 进程专属目录；Wallpaper Engine
的 32/64 位 Hook 也复用同一部署机制，避免目标进程无法加载受保护的 MSIX 安装目录。正常退出后
即使副本仍在目标进程中，也不会锁住便携目录、安装目录或下一次构建的输出文件。启动时会清理
已经不再占用的旧副本，并回收旧版本使用过的 `%TEMP%\SnowDesktop\TaskbarHook\`、
`RuntimeHooks\` 和 `ShellHook\` 目录。

打包脚本会为任务栏、开始菜单、搜索和系统设置等 Shell 场景生成透明的
target-size、`altform-unplated` 和 `altform-lightunplated` 图标，并通过
Windows SDK `makepri.exe` 创建 `resources.pri`。16–48 像素使用简化图标，
60–256 像素使用完整图标。MSIX 的包级 PRI 会合入 Windows App SDK 自带的
`Microsoft.UI`、`Microsoft.UI.Xaml` 和运行时资源图，使安装态 WinUI 能加载主题
字典。生成索引时只暂时排除已经由应用 PRI 或组件 PRI 覆盖的重复输入，完成后会
恢复 `SnowDesktop.pri` 与 WinUI 根目录资源，并校验上述组件资源图确实存在。

包清单中的支持语言由 `lang\*.json` 文件名自动生成。文件名必须是有效的
BCP-47 语言标签，例如 `en-US.json`、`zh-CN.json`。默认语言 `en-US`（如果
存在）始终排在清单首位；Partner Center 会据此识别软件包支持的语言。

## 发行文件的本地签名

`scripts\release.bat signing-status` 检查 Windows SDK 工具、当前用户个人证书库
和本机签名配置。也可加 `-Json` 读取机器可读结果。Certum 云证书下发后，在
SimplySign Desktop 登录并连接证书。如使用实体令牌，接入令牌并让 Windows
加载证书。运行检查，确认目标代码签名证书有私钥，然后把其指纹写入本次
PowerShell 会话。自动签名默认关闭，证书确认就绪后再把开关设为 `1`。

```powershell
.\scripts\release.bat signing-status
$env:SNOWDESKTOP_SIGNING_THUMBPRINT = '<代码签名证书的 40 位指纹>'
$env:SNOWDESKTOP_SIGNING_ENABLED = '1'
.\scripts\release.bat signing-status
```

可将指纹和开关保存为本机用户环境变量。进程环境中的显式值优先，
缺少进程值时，脚本直接读取当前 Windows 用户的设置。
把对应范围的 `SNOWDESKTOP_SIGNING_ENABLED` 设为 `0` 即可暂停自动签名，指纹配置可以保留。
续签或换证后用新指纹更新配置。从配置已生效的终端运行 `package`、`prepare`、
`package-steam` 或会重新打包的 SteamPipe 命令。使用已有构建时传入
`-ArtifactRun <runId>`。PIN 和登录由 Certum 客户端或令牌交互处理。

- 便携版和 Microsoft Store 包共用同一份已签名载荷，包括主程序、`snowwidget.exe` 及其
  组件技能副本、运行助手和 Hook DLL（含随包分发的 32 位版本）。
- Steam 另签署启动器、Workshop Manager 和两种布局中的 Steam Bridge。
- 签名在最后一次二进制资源改写之后、生成 Steam 内容清单及 ZIP/MSIX 之前执行。
  Windows App SDK、VC 运行时、`steam_api64.dll` 等第三方依赖沿用原始文件。
- SignTool 使用 SHA-256 和 Certum 的 RFC 3161 时间戳，并校验签名、证书指纹和时间戳。
  开启签名后，指纹缺失、证书不可用或签名校验失败会中止打包。关闭时，脚本提示跳过签名。
  `package-info.json` 和 Steam `manifest.json` 的 `payloadSignerThumbprint` 记录实际使用的指纹。

首次使用正式证书时，复用一份已保存的候选，运行 `package` 和 `package-steam`。
从 ZIP 中各解出 `SnowDesktop.exe` 和 `SnowDesktopLauncher.exe`，在文件属性的
「数字签名」页核对签名有效、签发给目标主体且有时间戳，并从便携版正常启动程序。
Steam 与商店渠道的安装、启动验证应使用各自的测试分支或测试包。

参考 [Certum 的 SignTool 指南](https://files.certum.eu/documents/manual_en/CS-Code_Signing_in_the_Cloud_Signtool_jarsigner_signing.pdf#page=9)
及 [Microsoft Store 的 MSIX 签名说明](https://learn.microsoft.com/en-us/windows/apps/publish/store-readiness-checklist#signing)。

## Microsoft Store 身份

正式产品的公开身份保存在 `packaging\store-identity.json`。Partner Center
中的 Identity、Publisher、PFN、Package SID 或 Store ID 变化时，应同步更新
该文件。

未配置正式身份时，可以生成仅供结构验证的开发包：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass `
  -File scripts/package_release.ps1 -Development
```

开发 MSIX 默认没有外层签名，供本地结构检查使用。正式商店上传包保留 Partner Center
的 Publisher，商店负责外层 MSIX 签名。如需旁加载测试，显式为外层 MSIX 签名，证书
主题须与清单 Publisher 完全一致，测试机也须信任该证书。

以下参数只签外层 MSIX。可通过 Windows 的证书导入界面将测试 PFX 导入个人证书库，再按指纹签名：

```powershell
.\scripts\release.bat package -CertificateThumbprint 0123456789ABCDEF0123456789ABCDEF01234567
```

机器证书库可额外传入 `-CertificateStoreLocation LocalMachine`。这种方式不会把
PFX 密码放进 PowerShell 或 SignTool 的子进程命令行。无密码 PFX 仍可使用
`-CertificatePath`，但脚本不再接受明文 `-CertificatePassword`。PFX 和 Partner
Center 登录材料不得提交到仓库。
