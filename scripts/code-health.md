# C++ 代码健康调查

## 检查未列入工程的源码

在仓库根目录运行。只读取工作树和已有的 Visual Studio 工程，不配置、不编译、不删除文件，也不读取提交历史。

```powershell
python -B scripts/code_health_sources.py
```

默认在 `.build` 和 `.build/candidate-slots/*/output` 中按 CMake 生成时间选择最近的工程。可用 `--build-dir <目录>` 指定已有主工程输出目录。工具只读取主解决方案和同一输出目录下的 `dock_minimize32`、`wallpaper_hook32` 解决方案所列的 C++ 工程，忽略遗留的独立 `.vcxproj`。缺少所需工程、检测到生成时间过旧或候选 CMake 清单与当前工作树不符时退出码为 2。此时按[源码清理规则](../.agents/rules/source-layout.md#旧代码与文件清理)核对目标声明，不自动发起构建。

用以下命令查询缺少包含路径的头文件和直接引用者。

```powershell
$report = python -B scripts/code_health_sources.py --json | ConvertFrom-Json
if ($LASTEXITCODE -eq 0) {
    $report.unlisted
    $report.headersWithoutPath.PSObject.Properties | Select-Object Name, Value
}
```

| 结果字段 | 复核方法 |
| --- | --- |
| `unlisted` | 实现未列在 `ClCompile` 中，也未找到从编译单元进入的包含路径。核对是旧实现遗留，还是新文件漏接目标 |
| `includedOnly` | 实现通过包含进入其他编译单元。核对包含方及条件，不按独立编译单元处理 |
| `headersWithoutPath` | 头文件或 `.inc` 缺少从编译单元进入的包含路径。值列出直接引用者，可识别仅在旧文件之间互相包含的情况 |
| `missingFiles` | 工程的 `ClCompile` 或 `ClInclude` 引用了工作树中不存在的文件。核对改名、删除和生成步骤 |

范围沿用下文的三个源码根和生成文件排除项，计入未被忽略的新文件。测试源码只参与追踪包含关系。工具按路径匹配解决方案列出的所有配置和目标，`compiledItems` 是清单收录数，实际编译情况还受配置、目标选择和条件影响。检查输出中的 `BUILD_TESTING`。包含图用双引号字面量、同目录、源码根和常用包含目录近似解析，可能遗漏宏、尖括号、生成文件、PCH 或外部调用，也可能计入关闭的条件分支。退出码 0 表示扫描完成，删除前仍需核实用途。

用 PowerShell 7 把 `python -B scripts/code_health_sources.py --json` 的完整输出通过 `Set-Content -Encoding utf8` 保存到忽略的任务目录。下次加 `--baseline <原报告.json>`，先查 `changes` 的 `added`、`noLongerListed` 和 `remaining`。未再列出的文件可能已删除或重新接入工程。工程集合、配置或源码范围变化后分开查阅两份完整清单。

## 按需静态审查

先查[项目静态审查记录](README.md#静态审查记录)，复用已有决定。保存报告时使用 UTF-8。筛选或比较前保留完整清单，导入前预览。独立架构检查与结构审查使用同一组 SR 编号。

在仓库根目录选用下列命令。输出为 JSON，`counts` 按规则计数，`findings` 带定位和证据，`evidence` 保存清单与统计。退出码 0 表示完成扫描。非零时检查错误和 `uncovered`，不得报为通过。完整报告保存在各自的忽略任务目录。工具不改源码、不配置工程、不触发产品构建。

```powershell
python -B scripts/code_health.py cleanup
python -B scripts/code_health.py logic --unit src/platform/window_support/window_support_runtime.cpp
python -B scripts/code_health.py structure --lizard "$out/env/Scripts/lizard.exe" --jscpd "$out/js/node_modules/.bin/jscpd.cmd"
python -B scripts/code_health.py contracts --release v1.0.21.0 --widget-checks
```

- `cleanup` 复用工程清单，再看标识符只出现一次的函数和成员、停用分支、引用较少的 IPC 设置、资源 ID、图片和语言键。核对同名符号、注册表、回调、动态键与打包消费者。词法结果仅供复核。
  菜单和快速导航图标按 `sources.json` 核对 SVG、PNG 摘要，图标主题预览按来源表核对矢量路径。再查 `resource.rc` 注册、资源 ID 定义及使用方。匹配的图源只列入 `evidence.verifiedIconSources`。缺文件、摘要不符、派生关系或注册异常列为 `image-source-mismatch` 待核实。
  桌面样式预览按 PreviewCollection 数组和 PreviewApps 的调用参数还原图标路径，在 `evidence.previewIconConsumers` 中保留依据。静态可还原的图标缺文件时报告 `image-reference-missing`。仅有目录打包或前缀相同的图片仍需复核。
  语言键优先查直接字面量，再查 CMake 生成、Workshop Manager 的唯一英文反查、边缘光参数、桌面样式、星期、投影模式和面板枚举循环。`evidence.indirectLanguageKeys` 列出间接使用的位置与方式。只有前缀匹配时仍需复核。此检查不验证译文质量或运行时可达性。检查口径变更时另存新基线。
- `logic` 从现有主工程提取 Release x64 的 C++20 参数。用 `--project` 指定共享源码所属目标名，可重复传 `--unit`。结合 Clang 不可达与恒定条件诊断、clang-tidy 和静态分析器检查分支、赋值、空指针、未初始化、移动、所有权及直接包含。核对前置条件是否排除主路径，不能根据一条提示断言必走回退。非标准单文件参数、解析错误或版本不匹配时回到真实工程复查。
- `structure` 使用下文的 Lizard 和 jscpd，按 `--ccn` 筛选复杂函数（默认 20），对照重复片段两端和生成工程的目标引用及环。包含和职责检查复用 `code_health_architecture.py` 的 `scan()`，缺失时报告未覆盖。引用也可能仅约束构建顺序。
- `contracts` 对照 Lua 注册、回调、声明、功能、清单读写、内置包权限、命令、控制协议、设置反射和指导。清单字段合并包校验和运行时脚本读取入口，`evidence.scriptOnlyManifestFields` 单列仅在脚本读取器中提取到的字段，仍需复核包校验与信任规则。可选 `--release` 使用本地版本标签，仅静态读取。比较删除、疑似改名、参数必填性、约束、类型、初始值和权限变化，核对 `evidence.uncompared` 中缺少的旧格式。可选 `--widget-checks` 复用现有 Release 的 `api-contract`、`docs --list feature`、`docs --check` 和 `scripts/widget-api-check.ps1`。二进制与源码分别判断。动态注册、嵌套校验、迁移及运行语义仍需核查。

用 `--module src/dock` 过滤主路径，保留跨模块分析范围。用 `--baseline <同分区完整报告.json>` 比较同口径结果，查看 `changes.added`、`remaining`、`noLongerReported`。路径、规则和稳定身份用于匹配，行号只供定位。工具失败或范围不同则分别复核。

已有 [MSVC 分析报告](https://learn.microsoft.com/en-us/cpp/build/reference/analyze-code-analysis) 时优先运行 `python -B scripts/code_health_sarif.py before.sarif after.sarif`。SARIF 2.1 使用规则、相对路径及指纹或内嵌源码片段匹配。不同检出目录用 `--baseline-root` 和 `--current-root`。默认旧项缺失列入 `unconfirmed`。核实两次执行成功且目标、规则、配置和覆盖范围一致后才传 `--same-scope`，此时只表示不再报告。已知执行失败、分析目标不一致或缺少匹配依据会拒绝比较。

## 跨版本调查

从两处取候选。第一处是产品源码本身，包括平时少改的公共头、状态所有者、多处实现的同一规则和跨目标依赖。第二处是历代开发分支的共同修改。两组分别取样，再打开调用方核对修改原因；发布前的集中开发、目录迁移、协议常量和独立二进制的相似接线都可能放大指标。

## 建立可复查的基线

在仓库根目录的 PowerShell 7 中运行。每个基线使用新的任务证据目录。首次分析用 Python 标准库和 Git 固定源码、主线和各本地 `release/*` 提交。重放已有调查可向脚本传入 `--replay <上次的 inventory.json>`。

```powershell
$out = Join-Path $PWD '.codex-probes/health-baseline-example'
python scripts/code_health_inventory.py "$out/inventory"
$inventory = Get-Content -Raw "$out/inventory/inventory.json" | ConvertFrom-Json
Import-Csv "$out/inventory/files.csv" | Sort-Object { [int]$_.reachableIn } -Descending | Select-Object -First 15
Import-Csv "$out/inventory/files.csv" | Sort-Object { [int]$_.physicalLines } -Descending | Select-Object -First 15 path,physicalLines,directIn,smallCommitTouches
Import-Csv "$out/inventory/cochange.csv" | Select-Object -First 15
```

- `files.csv` 记录当前路径的直接引用者、可反向到达的文件、直接引用数及开发提交数。`includes.csv` 可沿边检查实际依赖。范围包括 `src/`、`tools/snowwidget/` 和 `steam_bridge/src/` 的原生源码，排除生成的 acrylic 噪声数组。项目维护的上游改编代码须再按第三方声明甄别。新增源码根或生成文件时复核脚本内的范围。
- `physicalLines` 统计提交快照中的物理行，含注释、空行和末尾无换行的最后一行。复查长文件时，对照函数跨度、调用方、资源或状态所有者，找出可以单独迁移并验证的职责。比较前后规模时用相同源码范围，留意代码移入头文件或 `.inc` 后的实际依赖。
- 包含图只解析双引号字面量，依次查同目录和所属源码根。它包含未启用的条件分支，遗漏宏、SDK、生成头、PCH、其他目标包含目录及链接边。`reachableIn` 是文件数。判断消费者时，再核对当前 CMake 源清单和已有 File API 的 Release 配置、目标源及依赖；记录与当前版本不匹配的旧回复。
- Git 取各开发分支可达提交的并集，剔除 `main` 可达提交和合并提交。计数单位是触及文件的提交。一次改动超过 20 个范围内原生文件时，仅保留频次，排除该次共改样本。`cochange.csv` 同时给出共改次数和两端各自的小提交数。复核重命名用 `git log --follow --no-merges --branches=release/* --not main -- <单个文件>`，再读代表性差异。早期只有发布压缩历史的时期缺少开发粒度。

对照版本标签可区分同一次开发中的多轮尝试和持续跨版本存在的结构。以下示例用文件名跟踪目录迁移，记录同名路径及文件内容的 Git 对象 ID。解释前核对每个标签下的路径，文件改名时补入旧名。标签代表 Git 源码快照，实际分发版本另查发布回执。

```powershell
$symbolFile = 'large_icon_config.h'
git tag --list 'v*' --sort=version:refname | ForEach-Object {
    $tag = $_
    git ls-tree -r $tag -- src | Select-String -Pattern ("/" + [regex]::Escape($symbolFile) + '$') |
        ForEach-Object { "$tag $($_.Line)" }
}
```

在同一源码快照运行 [jscpd](https://github.com/kucherenko/jscpd) 和 [Lizard](https://github.com/terryyin/lizard)。以下命令使用任务私有工具目录；已有相同版本可直接使用。清单内工作树差异需要单独保存，与提交快照分别说明。

```powershell
uv venv --python 3.13 "$out/env"
uv pip install --python "$out/env/Scripts/python.exe" lizard==1.26.1
npm.cmd install --prefix "$out/js" --no-audit --no-fund --no-package-lock jscpd@5.4.3
$cpd = "$out/js/node_modules/.bin/jscpd.cmd"
$lizard = "$out/env/Scripts/lizard.exe"
$tree = New-Item -Type Directory "$out/tree" -ErrorAction Stop
git archive -o "$out/source.tar" $inventory.source -- src tools/snowwidget steam_bridge/src
tar -xf "$out/source.tar" -C $tree.FullName
$pattern = '**/*.{h,cpp,hpp,cc,c,cxx,inc}'
Push-Location $tree.FullName
try {
    & $cpd . --pattern $pattern --ignore '**/acrylic_noise_asset.h' --mode mild --min-lines 8 --min-tokens 80 --max-size 4mb --reporters json --output "$out/clones" --baseline "$out/fingerprints.json" --update-baseline --fail-on-empty
    if ($LASTEXITCODE) { throw 'jscpd failed' }
    & $lizard -l cpp . -x '*/acrylic_noise_asset.h' --csv -o "$out/functions.csv"
    if ($LASTEXITCODE) { throw 'Lizard failed' }
} finally { Pop-Location }
```

记录 jscpd 的 `sources`、`clones`、`duplicatedTokens`，保留报告、指纹与参数。单文件大小上限须覆盖所选源码：默认 1 MiB 会跳过 `widget_engine.cpp`。阈值以下的短文件及工具不识别的扩展名也会影响分母。Lizard CSV 的第 2、7、8、10、11 列分别给出函数 CCN、路径、名称及起止行。对分派器要读真实分支、状态写入和取消路径，宏和本地 lambda 会影响估算。

## 选择并验收一个单元

在任务记录为每项写下稳定的符号、调用方、状态的创建/写入/销毁者、目标和一项可观察的验收结果。标出适合先迁移的消费者、应保留的差异和退回边界。按职责问题的影响、证据可信度和能否单独验证安排批次，保留一项已审阅的合理重复作对照。

同一规则在多个消费者中执行时，先确认输入、默认值、异常和输出兼容，再迁移到实际所有者；调用方保留自己的业务策略。跨生命周期的服务可先在现有入口后引入窄接口，旧实现继续工作，每批迁移一类调用并比较结果；适合确实需要多批替换的路径。参考 [LLVM 的 JSON 输出实现](https://github.com/llvm/llvm-project/blob/main/llvm/lib/Support/JSON.cpp)、[Fowler 的 Branch by Abstraction](https://martinfowler.com/bliki/BranchByAbstraction.html) 和 [Software Engineering at Google 的分批变更实践](https://abseil.io/resources/swe-book/html/ch22.html)。

## 后续改动的增量复查

1. 从已保存的 `inventory.json` 取基准 SHA。用 `git diff --name-status -M <基准> HEAD`、`git diff HEAD --name-status` 及 `git ls-files --others --exclude-standard` 取得新增、重命名、已提交和在编改动。按变更路径查询原始 CSV、反向包含与候选清单，历史增量使用 `git log <基准>..HEAD -- <路径>`。模块变更时只复读相关调用方。分支历史重写、源码根、包含关系变化或工具口径改变时，重建对应证据，保留原基线。
2. Lizard 可用 `-f <路径清单> --csv` 仅查涉及的源码。克隆是跨文件关系，应保留未改对照语料。将同口径的新快照放在新的目录，使用上面的 jscpd 参数，传入原 `--baseline` 并**去掉** `--update-baseline`，将报告输出到新目录；检查 `isNew`、两端符号和旧片段。移动、上下文或阈值边界可能改变指纹。单个文件的局部扫描不能发现与库内未改文件的新重复。
3. 一批只比较事先选定的规则定义数、依赖边、业务写入点或真实入口结果。将本批结论、限制和待办写入忽略的任务目录，并在本地提交正文记录关键指标及验收命令。现有手动 CI 入口可按需归档同样的报告；默认编译、CTest 与 CI 无需新增步骤。
