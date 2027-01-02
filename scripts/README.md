# 项目脚本

标准 Visual Studio/MSVC 目标默认启用 `SNOWDESKTOP_SOURCE_DEPENDENCIES`。源码 `VS_SETTINGS` 沿实际对象目录生成报告，普通编译单元共享目录以保留 `/MP` 批次，同名源码沿 CMake 的独立对象目录隔离；目标/配置、C/C++、子目录库和 CMake PCH 均覆盖，独立32位 Hook 接入同一模块。已有 XAML/源码元数据保留。关闭选项仅供明确的兼容/性能对照，缺少报告的证据保持不完整；报告启用不等于源码/运行时语义已闭合或可自动复用结果。

逐测试依赖观察保存在 coverage 的 `dependencyManifest`：共享文件身份只保存一份，逐条证据引用清单路径、SHA256 和测试摘要。`build_test_dependencies.ps1` 读取生成的 MSBuild 项目引用、编译器 `/sourceDependencies` JSON（存在时）、编译/链接读取日志及 CTest 显式运行文件，记录具体缺口和采集时间。FileTracker 会过滤 Temp/AppData 等目录，缺少源码报告不能推导依赖完整；标准目标尚未统一启用报告。`Get-TestDependencyAdvice` 可按变化路径给出目标/用例建议；未映射变化或记录不完整时保留运行建议，不删除显式计划。源码闭合、运行时动态加载、外部状态与语义依赖仍未全部闭合，`reuseAllowed=false`，不据此跳过构建或测试。

本目录统一保存开发、测试和发布入口及其实现：

普通 Release、Debug、测试及 IDE 包装入口先取得本地执行权，再提交持久 Run 并观察结果；执行权冲突不要求关闭软件，退出观察方不会取消已提交执行。新协作批次使用第4版候选协议，所有等待方读取同一冻结尝试的结果；活动第1～3版批次保留原执行方式。独立启动、观察和显式取消仍可用 `build.bat run`：

第4版在首位非独立成员就绪时启动一次接纳窗口。此后最多再接纳 3 次新成员或新续修来源，最晚 5 分钟停止接纳。续修保留整个来源的验证义务。已有成员仍可用同 ID 重开，重开和撤回都不会增加额度或重置时限。原先已封闭的批次保持封闭。

全员就绪且检查通过就尝试冻结，不固定等满窗口。只有正在执行 `begin` 的其他宿主任务，或正准备加入且在 `task-stage ID -TaskRevision N -JoinSoon` 声明意向的任务，才可能触发一次最多 15 秒的等待。声明 30 秒内有效，不授予编辑权限，调查登记、独立任务及已关闭任务不会自动延长等待。两项时限取较早者。到期停止接纳新成员，已获准的编辑仍须就绪或明确撤回。新申请保留原进程等下一批。用 `status ID -Compact` 查看 `admission` 和 `membershipSealed`。
所有成员就绪并通过所需检查后，Run在原工作区短暂持有执行租约捕获源码和工具快照，保存不可变的
`<run>.candidate-binding.json`，再把冻结尝试移入 `state.activeCandidates` 并释放原编辑窗口。
随后在稳定私有编译槽排队、编译、测试和保存运行文件。新编辑与旧候选运行可以并行；旧结果只退役其对应尝试。

同一检出同时在途的两个共同候选可以共享一次产品编译。后批在捕获时登记 `joinProduct`，必须赶在前批产品完成前。取得唯一编译目录后重新核对来源请求、源码、上下文、相邻快照、执行结果和实际分发文件。前批通过且目录未重置、文件逐一匹配才引用，后批回执的 `productBuild.sharedFromRun` 指向来源。测试配置还要核对双方计划、CMake 缓存和 CTest 清单，不匹配时重新配置。显式 full、缺失或不匹配时执行自己的构建。仍为后批独立保存产物、核对是否需要激活、按原计划核验测试。仅凭历史源码摘要不会跳过构建或测试。前批失败时，如首条编译错误的源文件内容仍相同，会提示核对依赖和共同续修。

候选编译无需提前关闭原检出的 SnowDesktop 或重启 Explorer。编辑、就绪、等待资源和编译期间，
原检出的应用与 Hook 占用观察只作为信息保留，不阻断独立候选，也不构成要求用户退出或追加进程处理参数的理由。

共同候选的完整 Release 产品构建成功后，立即保存运行文件并更新本检出 `.build/Release`，再开始测试；后续测试失败不撤回已交付的新构建。`productBuild`、`artifact`、`activation` 和最终测试结果分别保留。替换只处理已校验清单内的运行文件，保留原启动参数、`data/` 和 `data.debug/`；正在运行时先正常退出宿主，更新后恢复运行，旧运行文件保存在 `.build/activation-backups/`。本检出应用未运行时只安装新文件，回执为 `installed`，保持关闭以供下次启动；其他安装目录中的应用保持原状。本检出进程存在但控制窗口尚不可用时明确失败，保留现有文件。较旧源码快照不会覆盖已安装的新快照。复制或启动失败时恢复旧运行文件及原先的运行状态并记录失败，不把切换失败写成构建失败。Hook 已载入的外部进程保持运行，其现有映像在正常重启前仍属于旧构建。补切已有产品可使用 `scripts/build_activate.ps1 -ArtifactRun <runId>`，不需要等待或重跑测试。
只读 `status -Batch B`、`wait ID -Batch B -Revision R`、原始日志及逐条证据仍绑定原批次，不能将新窗口的结果替代旧结果。
候选 Run 结束及成功激活后自动清理旧运行文件：通常只保留一份当前产品候选和一份最近回滚备份。
新产品尚未激活或 Run 仍持有执行租约时暂时保留对应产物；打包、发布运行文件和激活通过共享租约保护，
清理独占租约不可用或旧 DLL 仍被占用时延后到下一次构建。
打包成功、失败或退出时均释放读取租约，避免常驻发布界面阻止后续清理。只淘汰 `candidate-artifacts/<run>/runtime/`
和旧 `activation-backups/`，保留不可变产物清单、哈希、Run、发布及验证记录，并为已清产物写入 `retention.json`。
失败激活留下的恢复备份在后续成功激活前保留，不以旧的成功回执覆盖尚未完成的恢复需求。
已淘汰运行文件不能再作为旧构建执行、验收或打包，应选择保留的构建或重新构建；共用编译工作区、`Release/data/`
和 `data.debug/` 不参与清理。可在加载 `build_entry.ps1`、`build_protocol.ps1`、`build_candidate.ps1`、
`build_candidate_artifacts.ps1` 后调用 `Invoke-CandidateRuntimeRetention <仓库绝对路径> -Preview` 查看计划，
去掉 `-Preview` 执行同一策略。此规则不自动删除 `artifacts/` 发行包或 `.codex-probes/` 调查材料。
活动候选最多32个，达到上限会等待；未配置权重时仍遵守同仓库重型执行互斥，不声称公平排队或自动依赖闭合。
明确的全空计划直接发布 skipped，不复制源码、不创建Run或编译槽，也不计作测试通过。
捕获失败、所有者退出或部分发布均保留证据，只能按原尝试显式检查/恢复；没有超时接管或自动重启。
独立候选进程操作只检查私有输出；原工作区的应用和Shell不参与其构建产物替换。
私有 Release 的 `SnowDesktop.exe` 缺失或 PE 节不完整时，执行器在原租约内把无效文件和该目标的链接跟踪移到 `collaboration/link-recovery/`，保留编译对象再走正常编译命令。
应用控制窗口短时不可用时，激活会在同一租约内等待最多 4 秒，随后返回原 Run 的补切命令。
明确恢复上一轮可用 `scripts/build_activate.ps1 -ArtifactRun PREVIOUS -RollbackFrom CURRENT`。回退比对当前激活和两个产品清单，以现有运行文件、旧产物或激活备份中的匹配文件恢复。只处理产品清单内的路径，验证失败时保留当前版本。
回退另存 `.build/collaboration/<id>.rollback.json`，保留原始激活回执和防止过期候选覆盖的时间上限。
`tests -Mode verify -PlanBatch B` 对第4版基线只核对现有私有槽，不倒退或重新准备源码。
槽仍匹配时，保留活动去重、订阅及前后校验，在私有租约下仅执行已配置测试；原工作区可继续编辑。
槽、二进制、测试定义、显式运行文件或工具上下文变化时拒绝补验。无编译复验容许仅打包模块 `deployment_payload.psm1` 和 `packaging_input.ps1` 与原执行器不同，测试仍从冻结源码运行。候选上下文不符时显示变化字段名。

```bat
scripts\build.bat task-open my-task -TaskName "当前调查任务"
scripts\build.bat run start -Task my-task -Action tests -Mode name -Filter localization_contract
scripts\build.bat run status -RunId <runId>
scripts\build.bat run wait -RunId <runId> -Seconds 30
scripts\build.bat run cancel -RunId <runId> -Task my-task
```

无需编译的补验使用已有稳定批次，测试名称是精确逗号列表，不是正则：

```bat
scripts\build.bat run start -Task my-task -Action tests -Mode verify -PlanBatch <baselineBatch> -Filter Alpha,Beta -Reason "补验原候选"
scripts\build.bat run wait -Task my-task -RunId <runId> -Seconds 30
scripts\build.bat run unsubscribe -Task my-task -RunId <runId>
```

`verify` 不配置、不编译、不整理产物。基线须有完整的 v2 测试定义身份和实际二进制/显式运行文件记录；旧批次记录不足会拒绝补验，不自动补建或猜测匹配。开始时、取得输出租约后及结束时核对源码内容、现有 CTest 定义、实际产物和执行上下文。CTest 的动态 `COST` 不参与断言身份，其余声明保留。环境仅保存摘要，排除精确列出的执行凭据与遥测标记；变更测试环境会创建不同执行意图。必要时应使用相同 PowerShell 运行时/有效环境提交，以免保守地判为环境变化。

环境身份按子进程的有效值计算：包括 CMD 缺省的 `PROMPT` 和 pwsh 启动时置于 PATH 首位的可执行目录，其余 PATH 内容与顺序保留。不会修改系统或用户环境变量。`executionContext.environmentFields` 仅保存逐字段摘要；排队后校验失败会在 Run 错误中列出发生变化的字段名，原值不进入记录。执行仍沿用 `all-tests` 预设的并行与资源约束。

独立补验与批次测试都为本次执行保存依赖清单、已审阅文件输入的前后摘要和实际模块报告，并投影到原 Run 的逐条证据；不借用基线的观察，也不覆盖基线。补验期间已审阅文件输入发生端点变化时，结果为 `invalidated`，即使 CTest 返回通过也不能保留通过结论。未审阅或未插桩分别保留 `unclosed`、`not-instrumented`，不等于依赖闭合或获准跳过测试。

测试入口在本进程中移除 `CODEX_TOOL_CALL_ID`、`CODEX_THREAD_ID`、`CODEX_SESSION_ID`，结束后恢复调用进程原值。它们只用于智能体追踪，不参与输入身份，不传给配置、构建或测试子进程；其他环境输入继续逐字段绑定。测试若有意通过 CTest 的 `ENVIRONMENT` 声明显式设置这些名字，该声明仍参与调用身份。不能用变化的聊天/调用 ID 使同项补验重复执行。

相同活动意图在协调器事务内合并订阅，同 Task/需求修订/基线重复提交幂等。传递依赖未知的测试仍实际执行，原观察记录保持 `reuseAllowed=false`。撤回订阅与关闭等待者均保留执行；原所属 Task 取消有其他有效订阅的 Run 时需显式加 `-ConfirmSharedCancellation`，其他订阅者不能取消共享执行。等待时检查调用者 Task 的紧急消息。独立结果投影到 `.build/verification/<runId>.json`（schema 2），原始请求、覆盖、逐条证据和结果权威仍是 `.build/collaboration/runs/`；不会覆盖基线。第1～3版基线仍取得共享输出租约；第4版基线只租用仍匹配的私有槽，允许原工作区继续编辑，槽变化后拒绝补验。

已结束补验可通过单独审阅的 `resultReuse.kind=reviewed-native-files-v1` 契约引用。契约绑定具体原生二进制 SHA256、读取者/规则源码和已声明的全部文件输入；审阅范围仅含固定参数的纯规则及文件内容断言，没有网络、真实时钟、外部进程状态或桌面效果断言。当前生产契约为组件层规则测试的已审阅二进制；重新编译后哈希不同便恢复实际执行，不自动续签审阅。

`reviewed-native-files-v2` 另须显式声明布尔 `crossCandidate: true`，允许同一源码/输出位置的新候选引用兼容证据。
每个测试的兼容身份独立绑定调用定义、实际二进制/运行文件、审阅与文件输入、平台、工具、预设、有效环境、资源额度和验证实现；
索引保存在原 `verificationLedger`，不另建调度状态。整份候选源码和 CMakeCache 字节不进入该身份，
但仍进入活动 Run 的精确身份和当前候选准入。未知或未审阅测试保持实际执行，移动输出位置不在此契约范围。
引用保留原候选、原 Run 和原报告归属，另存当前候选、两种身份及引用凭据；兼容的失败/中断/活动记录阻止引用，
输入改变、证据损坏和 `-Fresh` 均不能被兼容索引绕过。此入口不自动裁剪构建批次已显式要求的测试；
依赖建议接入自动选择仍须单独验证。

凭据的 `checkedUtc` 使用保留100ns有效位且省略小数末尾零的UTC格式，避免PowerShell JSON往返改变其表示。
历史凭据只在该字段按等价UTC表示比较，其余内容精确核对；小数有效位、原Run或哈希变化仍判为不匹配，
只读投影不重写旧凭据。

引用仅限仍匹配的同一候选和完整选择集合：检查期间持有执行器共用的候选槽租约，重核源码、调用、产物、环境、文件端点、实际模块报告及原 JUnit；同一意图存在失败/失效/中断历史时不引用。平台信任边界为同次 Windows 启动、内核/ApiSet、有效用户权限和原生系统 CRT；AppInit、AppCert、IFEO、兼容层或应用旁加载重定向不在支持范围。缺少审阅、插桩、报告或平台依据时执行新补验。

命中返回 `status=referenced,reused=true` 和原 Run ID；`.build/verification/references/<id>.json` 保存任务/需求修订、原 Run/报告身份和本次核对凭据，Run 状态的 `references` 展示引用关联。引用的 `newExecution=false`，不创建新 Run/JUnit，不改原执行时间、请求者或通过记录。`run start ... -Fresh` 强制实际执行，适用于要求重跑或核查缓存的情况。普通候选批次在定向目标编译后自动按测试核对 v2 审阅证据：满足条件的条目引用，未知/变化/损坏/失败历史条目实际执行；显式 full 仍实跑全部声明项目。跨候选引用仅适用上述 v2 审阅范围和相同输出位置。

Run 状态与编译后选择账本通过同一 AtomicPublication 发布：仅共享占用32/33/1175在1秒内按20毫秒间隔重试文件替换，持续占用明确失败且保留原文件，不重放Run/调度或生产过程。

编译后意图保存为 Run 的不可变 `.test-intent.json`，绑定真实候选、原请求哈希和每项输入；它不是已结束基线或执行凭据。父执行器已持有槽位租约，核对不重复申请。`coverage.selected` 保留完整需求，`executedSelection`/`completed`/JUnit/重试仅含本次执行，`references` 保存独立凭据。全部引用时状态为 `fulfilled`，不创建空 JUnit 或伪造通过用例，最终结果的 `binaries`/`runtimeFiles` 为空且不发布新的测试运行包；最终发布再次核对原报告/凭据。引用不会注册为新的执行来源。

`start` 只提交一次执行，返回后工作进程继续持有自己的执行租约。请求以不可覆盖的改名发布到 `.build/collaboration/runs/<id>.request.json`。既有 Run 用 `status` 或 `wait`，`start/invoke` 拒绝带 `-RunId` 的调用。`wait` 最多等待 60 秒，未结束返回 10，紧急未确认消息返回 6。退出观察者保留 Run。显式 `cancel` 请求只作用于本次私有 Job，取消请求与完成回执分别保存。

启动必须获父 Job 允许脱离；拒绝时保留 `start-failed` 和原始请求，不退化成依附聊天的后台进程。执行者随后为编译和测试创建带 `KILL_ON_JOB_CLOSE` 的私有 Job，未继承执行租约或 Job 句柄；执行者异常退出会清理子进程。观察接口将已确认退出的执行者投影为 `interrupted`，保留最后记录和请求，不按心跳超时重新接管。继续执行需显式新建 Run。普通入口与协作入口均禁用 MSBuild 节点复用，避免旧工作节点逃出本次归属。

PowerShell 7 启动器通过原生进程 API 启动 Windows PowerShell 5.1 时，仅在子进程环境中移除继承的 `PSModulePath`，由 5.1 按自身规则重建默认模块路径，避免误载 7 版 Utility 等同名模块。父进程路径、普通 7 子进程及其他环境值保持原样；仅附加到当前 Core 进程的临时模块路径不会传给 5.1。此行为沿用 [Microsoft 对中间进程启动 Windows PowerShell 的说明](https://learn.microsoft.com/en-us/powershell/module/microsoft.powershell.core/about/about_psmodulepath#starting-windows-powershell-from-powershell-7)。启动就绪握手、六秒初始化预算和业务开始后禁止重放的规则不变。

普通入口保持 busy 时立即拒绝、前台日志与原退出码；已提交后由工作进程重新取得执行权。没有显式 Task 的普通调用会创建 `entry-<id>` 调查登记，结果结束后关闭；显式 `run start` 仍须传入已登记的 Task。`build_entry.ps1 -Task ID` 可把标准入口绑定既有 Task；IDE 配置与目标、测试筛选均保存到不可变请求。观察期遇到未确认紧急事件返回 6，保留 Run。请求和日志路径会显示在终端。

活动批次的 `ready-and-wait` / `finish` 遇到协作 Git 事务占用时，保留原等待进程、批次、编辑修订和总等待期限。等待前校验成员与修订，释放状态事务后再退避；期间仍可投递紧急事件并返回 6，不自动确认消息。Git 租约释放后继续同一就绪流程；超时保留登记并报告 Git 阻塞原因。按路径 `commit` 短暂遇到 Git 占用时会释放状态事务、等待后重查编辑修订、归属和已冻结内容。其他 I/O 错误及提交权限不变。

新提交的重型 Run 以实际 `git-common-dir` 绑定跨工作树资源额度，默认使用 `project-weighted-v1` 独占预算，同仓库参与协议的重型管线同时只准入一个。普通构建、IDE、测试执行和有实际构建/测试需求的新批次参与；`tests list/plan` 与无构建测试的批次记账不占重型名额。旧请求保持其 `project-heavy-v1` 或 `legacy-unbudgeted` 契约，不改写已提交请求或接管旧执行者。

Run 先取得本工作树的输出权，再等待共享项目名额；期间不做预检进程操作、配置、编译或测试。`waitingFor` 与 `waitIntervals` 记录实际阻塞及单调耗时，取消仍使用原 Task 和 nonce。操作系统文件句柄控制租约，正常完成、取消或执行者退出会释放；不按心跳或 PID 猜测回收。

普通产品 Run 未声明额度时默认申请不超过逻辑处理器的 75%（至少一个）和物理内存的 50%（向下取 256 MiB 的倍数），同时服从更小的项目策略容量。内存额度还按提交时可用内存降低：扣除策略的物理内存余量后取 75%，低端保留 3 GiB 运行额度（策略容量更小时服从策略）。`plan -Scope tool` 的非空计划默认使用工具额度：初始最多 2 GiB 内存，低内存时可降到 1 GiB（仍服从更小的策略容量）。CPU 保留既有默认以兼容 CTest 的 `PROCESSORS` 声明，较小计划可按已知测试需求显式降低。此默认保持独占执行；共享准入仍需显式声明。计划的 `projectResources/resourceAdvice` 在 ready 前给出冻结申报、保守编译基线、当时可用内存、系统余量及 `waiting-memory/memory-probe-fits`。共同批次按各成员真实需求合并，包含未申报或产品构建成员时保持普通产品预算。冻结请求与 CPU 上限不变，命令运行期间的补充内存另按下述事务登记和释放。

显式成对传入 `run start -CpuSlots N -MemoryMiB M` 可覆盖单次额度并按原条件选择共享。`run budget` 只读查询当前或尚未保存的建议容量，`defaultRequest/defaultToolRequest` 分别显示产品和工具的默认 CPU、提交内存和编译进程数。以活动 Task 调用 `run budget -Task ID -CpuCapacity N -MemoryCapacityMiB M -Reason "调整依据"`，仅在没有任何项目执行租约时更新公共 Git 目录中的策略，保留旧策略；请求绑定策略代际与哈希，排队期间改变策略会失效退出 5，不自动换用新额度。缺失已初始化策略时拒绝自动重建，须显式在静止状态恢复配置。项目 CPU 总容量默认保留两个逻辑处理器，至少一个；内存总容量最多为物理内存的 70%，以 256 MiB 预留，并保留至少 1 GiB 或物理内存的八分之一。准入检查当时可用物理内存，保守计入其他预留；余量不足时排队，不取消保护。

加权 Run 预留 CPU 和内存令牌，并对私有 Job 设置 CPU 硬上限；无法设置时拒绝执行。内存申报是准入与编译并发的估算，不设置为 Job 提交内存硬上限，实际峰值超过申报时继续执行。CPU 槽是整机逻辑处理器容量的份额，提交内存不同于工作集；外层 Job 或系统仍可能限制可用资源。每条 CMake 构建命令开始前，读取可用物理内存、其他 Run 的预留和生成工程依赖图；为构建工具留 1 GiB、转换余量留 256 MiB，普通 C++ 每路按 768 MiB、WinUI/PCH 或未能解析的工程按 2 GiB 估算，至少一路并受原 CPU 槽上限限制。工程分类沿实际 `ProjectReference` 检查，聚合或未知入口保守使用重型估算。这些数值是调度估算，尚非单编译器实测校准。

实际可用内存高于初始申报时，构建命令在同一 `budget.lock` 事务内非阻塞申请补充内存令牌；同时核对策略代际、项目容量和系统余量。共享 Run 有已排队请求时不扩占，锁繁忙或补充失败则在原额度内降低派发。补充令牌由非继承句柄持有，命令完成、失败或持有进程退出即释放；不另开编译槽、不重新配置或重编已完成对象。下一条目标命令重新计算，因此内存恢复后可增加并发，压力升高则减少；已运行的 MSBuild 命令内不改并发、不终止编译器。`stageEvents` 的 `compile-scheduling` 决策记录实际并发、分类、观测内存、原/补充额度与原因，`compileScheduling` 返回最近一条记录；冻结申报保持原值。旧冻结运行器没有此入口时继续原保守策略。

Visual Studio 构建设置单 MSBuild 节点、MTT 和本命令的 `MultiProcMaxCount`，单节点仍可派发多个编译进程；其他生成器使用相同的总并行数，不改变 CMake 缓存或 `SNOWDESKTOP_BUILD_TOOL_JOBS=0`。CTest 使用 CPU 槽数并核对测试的 `PROCESSORS`。带 Shell/应用进程操作、任意 IDE、需要配置的测试及含共享资源声明的补验保持独占。共同批次通过 `plan -ResourceCpuSlots N -ResourceMemoryMiB M` 声明，所有成员均明确加权时采用各项最大值作为共同 Run 申报；存在未声明成员则使用默认独占预算。不同额度的活动补验不合并订阅。

`resourceAdmission` 保存申请、实际排队观测和准入时点；Job 采样另存实际限制及用量，看板与 DSH 插件分别展示。新内存申报在采样中标记 `memoryBudgetMode=advisory`，`requestedMemoryMiB` 保留申报，`peakJobMemoryBytes` 记录实测峰值，未设置的 `committedMemoryLimitBytes` 为 null；历史记录中的数值硬上限照常读取，不改写旧结果。该机制仅约束同仓库接入协议的新请求，不能覆盖旧请求、独立手工命令或其他仓库，也尚无公平排队与动态优先级。性能测量仍检查未接入的竞争进程，不将排队时间当作编译时间或提速；实际宿主性能尚待测量。

新运行器在取得本检出输出或私有候选槽后，按进入同项目资源等待队列的顺序准入。队首继续使用既有独占或 CPU/内存令牌；较晚的小请求也要等待较早的大请求，避免长期争抢锁。准入后释放排队权，实际执行仍可按加权容量并行。顺序不代表任务优先级或跨项目公平性，默认额度保持不变。

等待票据的非继承排他句柄是存活依据。取消只撤回自身票据；执行者退出后，其他运行器仅在能独占打开该票据时移除已失去持有者的排队文件，不使用 PID、TTL 或心跳回收他人的容量。排队记录保存序号、位置、队首 Run 和实际准入时间；关闭观察者不改变顺序。队列或序号损坏明确失败，保留证据。已冻结的旧运行器继续原流程，未接入队列的调用不受此顺序保证。

`run status/wait` 的 `stageEvents` 读取同一 Run 下按进程分开的追加记录，保留单调时钟耗时、父阶段、真实退出码与日志路径。当前覆盖标准预检、入口管线，以及测试中的 configure/test-target-build/arrange/test-execute；编译与链接尚未独立采集，不按日志文字推算。阶段读取失败单独返回 `stageError`，不伪装成零耗时。CPU/内存/I/O Job 采样仍单独保存。

新 `begin` 创建协议 v3，v3 失败续修保留该协议；已有 v1/v2 批次不迁移。全部就绪后的冻结事务只保留一次 Run 预约，冻结计划以哈希绑定。独立执行器重新取得产物租约并接手 owner，验证预约、进程代际、计划和修订后执行；等待者退出不会回收该租约。启动被父 Job 拒绝时保留请求并公布共同失败，不回退前台执行。内部执行/发布接口只接受同一进程的真实 Run 所有者，环境变量或另一个调用方无法取得执行权。

批次执行先保存 `pending-result`，释放产物租约后再在状态事务中公布共同结果和退役；`publishedUtc` 与执行完成时间分别记录。共同结果带 `runId`，日志、资源和阶段沿用该 Run。执行者崩溃保留冻结状态与 Run 的 interrupted 观察，需核对真实进程后显式 recover；不因心跳陈旧或观察超时接管。取消仍须使用 Run 所属 Task，紧急消息让观察方返回 6，不取消实际执行。

工具、文档、组件和 `test` scope 的测试计划保留实际测试选择，不因此额外调用完整宿主 build.bat；测试目标仍由 CTest 清单及真实依赖动态构建，是否触及宿主运行资源仍由对应检查决定。其他 scope 保留标准宿主构建需求。scope 与依赖映射必须如实声明。

同一持久 Run 同时需要完整产品构建和测试时，Release 配置从已校验哈希的冻结计划启用 `BUILD_TESTING`，避免产品阶段关闭、测试阶段再开启而改变配置敏感的编译选项或嵌套项目。产品阶段仍只构建 Release 产品目标，测试阶段按所选目标检查全部依赖；普通 Release、Debug 和无测试计划保持原预设。此优化不跳过配置或依赖校验，也不自动复用测试结果。

WinUI 的 XAML 引用优先使用已解析的 `WinMDReferenceToCompile`，从 C++/WinRT 的输出目录发现项中去掉同名元数据副本，保留不同项目的元数据。生成代码引用原有 `pch.h`，编译器仍使用各目标自己的 PCH 元数据与强制包含；避免宿主和测试的绝对 PCH 路径互相改写生成文件。自包含运行文件整理前后应生成相同的提供者列表，不因副本位置改变重复编译。

`plan -Scope test` 用于已审阅确认只影响测试源码、夹具或测试数据的改动；`Inputs` 必须全部在 `tests/` 内，`Suites` 必须为 `selected` 且显式提供非空测试名。生产代码、CMake、预设、运行器或被产品读取的测试数据变化仍使用实际影响对应的 scope。混合批次或续修只要含产品构建需求，就保留该需求。此入口按 CTest 目标的真实依赖构建，部署目标声明的产品依赖照常执行；不会自动引用旧测试结果，也不声称完成了新的标准 Release 构建。产物已生成且身份匹配、无需重编时仍使用前述 `verify` 入口。

尚未完成 codegen/compile/link、资源锁和编译单元计量、面板接入。资源采样缺失用不可用或 null 表示，不作为零占用或性能改善。此入口不等同于 B 批全部完成。

- `build.bat`：默认无进程副作用的 Release 编译；
- `build_debug.bat`：默认无进程副作用的 Debug 编译；
- `test.bat`：按完整、快速、核心、标签或名称构建并运行 CTest 测试；
- `test_manager.ps1`：从 CTest 清单动态选择测试及其构建目标，避免在脚本中重复维护目标列表；
- `widget-dev.bat`：同步并监听本地 Lua 组件，保存后热重载，无需重复编译；
- `steam-dev.bat`：以正式 App ID 创建临时本地 Steam 上下文，运行主程序、创作者管理器或 Bridge，退出后安全清理；
- `steam_local_deploy.ps1`：默认只读预检，将构建载荷显式部署为 Steam 安装根内隔离的 `steam-local-dev` runtime；
- `release.bat`：无参数打开发布 TUI，带参数作为 Agent/自动化 CLI。

- `release_manager.ps1`：统一发布状态、打包、本地合并及官方源码仓库发布流程；
- `package_release.ps1`：生成携带版、MSIX、符号包和商店上传包；
- `package_steam.ps1`：生成 Steam 专属载荷，只允许在 `SnowDesktop.Runtime` 中携带 `steam_api64.dll`，拒绝 SDK 头文件、导入库、工具和 `steam_appid.txt`；
- `steam_pipe.ps1`：为 Steam 专属载荷生成 SteamPipe VDF，支持不上传的 Preview、固定私有开发分支上传和独立确认的公开分支上传；
- `write_deployment_manifest.ps1`：由 MSBuild 调用，生成确定性的 WinAppSDK 自包含部署清单；

发行打包使用保存的 Release Run，不再读取活动 `.build/Release`。可将
`-ArtifactRun RUN_ID` 传给 `package_steam.ps1`、`package_release.ps1`、
`steam_pipe.ps1` 或 `release.bat`，直接消费该次通过且输入稳定的构建。
不指定 Run 且需要构建时，打包入口通过统一执行器冻结源码并执行标准 Release，随后使用返回的
Run ID；不会在普通构建后猜测最近候选。`-SkipBuild` 使用已激活构建的明确 Run，
旧的残缺产物、失败或失效 Run 均拒绝，需从当前源码重新构建。
显式 `-BuildOutputDirectory` 仅兼容指向选定 Run 的已保存 runtime，不能作为任意目录兜底。

运行文件按部署清单的 `files`、实际 `buildPath`、`appxFragments`、`notices` 完整保存并在副本中复验；
运行版本切换也在安装前后复验整套部署。组件、语言和 CLI 来自同次保存产物，文档、许可、图标、
版本和打包模板来自同一源码快照的内容对象，导出至 `artifacts/vA.B.C.D/package-inputs/RUN_ID/source/`。
载荷元数据记录 `buildProvenance`（Run、快照、源码摘要、产物清单摘要及捕获时 HEAD），
其中捕获时 HEAD 不等同于包含当时未提交改动的源码提交。签名证书仍由显式参数提供；
快照未包含的本地商店身份需显式传入，不会从后续工作区静默混入。
- `deployment_payload.psm1`：供携带版、MSIX 与 Steam 打包共用的清单校验、第三方运行时隔离、复制和 AppX fragment 合并模块；
- `squash_release_to_main.bat`：只执行本地 squash、提交和标签；
- `widget_dev.ps1`：组件校验、开发目录同步与监听实现。

发布前先在版本分支冻结最终源码，复用身份匹配的最新标准 Release 构建完成全量自动测试及核心实机验收，并在版本分支记录候选身份和真实结果。已有基线包含全部待测用例的测试定义与运行文件且身份匹配时，可使用 `run start -Action tests -Mode verify -PlanBatch <批次> -Filter <测试名称>` 复用原产物；每次最多 128 个精确名称，须从候选实际全量选择拆批并核对全部结果，不能手工维护另一份清单。此入口目前要求基线已记录所选测试身份，并非可从任意仅产品构建直接运行全量测试。缺失或失效的测试目标应单独构建后再验证，不能为复用旧产物忽略输入变化。只有完成这些检查后才执行 `release.bat squash`；合并后核对文件树和发行包，并由用户测试本地 main 后决定推送。发现问题回版本分支处理，不在 main 追加验证提交。

常用命令：

```bat
scripts\build.bat
scripts\build_debug.bat
scripts\test.bat name "^behavior_settings$"
scripts\test.bat fast
scripts\test.bat core
scripts\test.bat label behavior
scripts\test.bat name "^behavior_search$"
scripts\test.bat list
scripts\widget-dev.bat widgets\reminders
scripts\widget-dev.bat widgets\reminders -Once
scripts\steam-dev.bat manager
scripts\steam-dev.bat bridge status
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\steam_local_deploy.ps1 -PayloadDirectory <已解压的干净携带版目录> -BuildId local-test
scripts\release.bat
scripts\release.bat status -Json
scripts\release.bat package
scripts\release.bat package-steam
scripts\release.bat steam-preview
scripts\release.bat steam-upload-dev -Yes -ConfirmVersion 1.0.5.0 -ConfirmPrivateBranch internal-dev
scripts\release.bat steam-upload-public -Yes -ConfirmVersion 1.0.5.0 -ConfirmPublicBranch public
```

当前第4版协作构建在独立候选目录中编译，预检只针对实际候选输出，不要求关闭原检出的应用或重启 Explorer。
完整 Release 产品构建成功后的运行文件切换由激活阶段负责，正在运行的本检出宿主会正常退出并恢复运行，
无需用户预先退出。任务栏与 Wallpaper Engine Hook 从进程专属临时副本注入；外部进程保持运行，
已载入的旧映像在其正常重启前继续使用。

旧第1～3版批次及直接写入活动运行目录的入口仍核对该输出目录的真实占用；只有确认占用目标路径、
取得执行权且即将编译时，才使用显式 `--close-application` 或 `--reload-shell` 处理。
这些选项不是独立候选构建的前置步骤。发布 CLI 保留 `-ReloadShell` 兼容参数；发行打包使用冻结候选目录
或已保存的 `-ArtifactRun`，无需为打包关闭活动应用或重启 Shell。
本地脚本、CI 和 IDE 共用 `CMakePresets.json` 中的配置。

Release/Debug 预设分别构建 `SnowDesktopReleaseBuild` / `SnowDesktopDebugBuild` 聚合目标，
原有单个目标名仍可用于定向构建。32 位壁纸捕获项目使用 `SnowDesktopWallpaperCapture32`
一次构建 Hook 和 injector；主项目的 32 位 Dock 子构建通过同一受保护入口记录编译遥测，
独立诊断输出沿用普通 CMake 构建。聚合只合并图遍历，不跳过执行权检查或依赖。

内部 Hook DLL、32 位 Dock host 和壁纸 injector 直接输出至 `SnowDesktop.Runtime`，
PDB 与导入库留在 Release/Debug 根目录，增量链接状态留在原中间目录。整理脚本仍校验并
重建私有运行时，但不会再移走链接器声明的输出。依赖整理前根目录 DLL 的外部工具应改用
私有目录；发行目录与现有打包接口保持一致。首次采用新路径需重新链接，不能计作热构建样本。

候选快照基础接口：

```bat
scripts\build.bat run start -Task task-a -Action snapshot -SnapshotInputs generated/config.h
scripts\build.bat run wait -Task task-a -RunId <runId> -Seconds 60
scripts\build.bat candidate inspect -Snapshot <snapshotId>
scripts\build.bat candidate paths
scripts\build.bat candidate paths -ExecutionSlot <historicalSlotKey>
scripts\build.bat candidate materialize -Task task-a -Snapshot <snapshotId>
```

快照使用持久 Run，等待当前编辑屏障和输出执行权；捕获时不会关闭应用、重载 Shell、配置或编译。
它保存仓库内未提交及新增文件、删除记录和存在的 `CMakeUserPresets.json`；忽略的生成输入须通过
`SnapshotInputs` 显式列出仓库相对文件路径（逗号分隔），不得将构建产物或协调状态作为源码输入。
网站与商店资产等独立仓库、子模块目录及重解析路径不能隐式并入快照。

捕获期间保持现存文件的只读共享句柄，拒绝写入、删除与替换，并复核输入名称及内容身份。
内容对象和完整清单保存在 Git 公共目录的 `snowdesktop-candidates/`，发布清单最后写入；半成品
不是成功结果。清单、对象损坏时保留证据并拒绝使用，不自动覆盖或删除。

内部仅读取清单时核对清单摘要、字段与相对路径语法，不访问假设的验证目录或尚未使用的内容对象。
`candidate inspect`、物化及执行准入仍以 `VerifyObjects` 核对真实对象路径、重解析点、大小和内容；
实际源码核对继续遍历真实目录并逐文件计算哈希，不以时间戳缓存替代内容校验。

候选编译统一使用一份稳定工作目录和排他执行租约，不再按上下文摘要、任务名或调用者指定的名称创建目录。
新检出默认使用 `.build/build-workspace/`；已有热目录可由 `.build/candidate-workspace.json` 的受限绑定继续使用，
不搬动缓存。旧 `Slot`/`CandidateSlot` 参数仅兼容已保存调用，不能选择第二份缓存。工具链与快照上下文仍逐次校验，
不同检出及配置在同一公共 Git 资源中串行使用这份目录；源码变化正常触发依赖重编，不能跨上下文冒用结果。
`candidate paths` 通过相同的 Git 公共目录和绑定校验，只读返回检出目录、公共 Git 目录、槽键、编译目录和迁移绑定 SHA-256。
`-ExecutionSlot` 可查询历史槽路径。无效绑定或槽键返回 2，错误写入标准错误流。
新 Run 的 `candidateExecution.pathProjection` 保存同一结果，供看板核对日志路径。
`materialize` 保留固定源码、输出目录，只复制变化的受管文件；未变化文件
时间及输出缓存保持原样。变化文件使用实际准备时间，防止原工作区在旧候选编译期间完成的编辑携带更早
时间戳、使后续候选错误跳过重编译。只删除上一个快照管理、且内容仍匹配的旧输入，不清理输出目录。活动工作目录
由操作系统文件句柄互斥，外部修改或文件冲突会拒绝覆盖。失败的部分准备须保留证据并在同一目录处理，不把
未完成目录当作有效候选。调用结束即释放本次准备租约；真正的执行者仍须重新校验并持有租约。

捕获及仅准备接口仍返回 `snapshotReady=true`、`executionReady=false`，不授予执行权。
显式执行使用独立的持久 Run：

```bat
scripts\build.bat run start -Task task-a -Action candidate -Snapshot <snapshotId> -CandidateAction ide -Targets SnowDesktopBuildCandidateExecutionTests
scripts\build.bat run start -Task task-a -Action candidate -Snapshot <snapshotId> -CandidateAction tests -Mode name -Filter "^localization_contract$"
scripts\build.bat run wait -Task task-a -RunId <runId> -Seconds 60
```

`CandidateAction` 支持 release/debug/ide/tests，配置必须与快照一致；debug 另传 `-Configuration Debug`。
不支持候选内 batch/plan/verify 或关闭应用、重载 Shell。提交时创建只读工具副本，快照须携带匹配的执行
工具；旧快照需要重新捕获。执行者在排队及运行期间保留工作目录、私有输出和源码文件句柄，结束或退出才释放。
候选执行在同一工作目录排队，仍遵守项目 CPU/内存准入；现有共享桌面资源继续独占。源码下的 `.build` 和
`.build_debug` 只允许映射到这份工作目录的私有输出，标准脚本、预设和 CMake 凭据检查保持生效。原工作区只保存
Run 请求、结果、事件及资源观测，候选执行不取得原工作区的输出租约，原工作区可通过正常 begin/claim 继续编辑。
不能直接在候选源码登记任务或用过期凭据编译。
受管源码被意外改动或准备中断时，可在排他租约下执行 `scripts\build.bat candidate repair -Task task-a -Snapshot <snapshotId>`：
原源码及物化记录先归档为恢复证据，再从已验证的内容对象恢复同一源码目录，不清空输出、对象文件或用户数据。
工具链、编译选项或预设发生实际变化时，第一次配置使用 `cmake --fresh` 原地更新配置；未变化的检出/配置切换不据此另建缓存。
完整快照仍记录 `PATH`，但无关的启动器路径变化不重置编译配置：缓存身份比较实际解析到的编译、链接和生成工具，以及明确的工具链环境字段。
无法解析的自定义编译命令保留对 `PATH` 的保守校验；从缺少实际工具身份的旧记录迁移时只重置一次，后续身份相同则保留已配置状态。
已知候选编译或生成工具的身份发生变化时仍保守重置，当前不按所选生成器过滤其他候选工具。
占用预检同时识别逻辑输出路径和其链接指向的实际目录；Release/Debug 分别观察，邻近目录的应用不归入本次输出。
只读检查不会关闭进程；显式处理占用仍须由持有执行许可的外层执行者完成。

Run 的 `candidateExecution` 关联快照、清单摘要、槽位及实际源码/输出目录；输入身份来自清单和逐文件内容，
不向上发现原工作区 Git。候选测试在 `<runId>.candidate-tests.json` 保留选择集合、定义、二进制、显式运行
文件及 JUnit 报告身份，包括测试失败。显式取消和执行者退出仅清理本次私有 Job，观察者退出不取消执行。
通过的 Release/Debug 候选另存独立运行文件，后续候选复用编译槽位不会覆盖这份副本。
`candidate artifact -Artifact <runId>` 只读核对清单、源码关联与逐文件哈希。Run 的可选 `artifact`
记录保存生产者和清单摘要；未发布完整清单的半成品不可用。产品包排除用户数据，测试仅保存明确的输出
文件子集，`test-files` 不表示完整产品运行包。此处不启用发布或结束结果自动复用。
SDK/包的传递文件依赖尚未闭合，仍为 `externalDependenciesClosed=false` 和 `reuseAllowed=false`。
没有启用已完成结果自动缓存、依赖驱动筛选或现有批次自动迁移；本接口是后续调度的执行基础。

标准入口的总并行以前述 Run 资源预算为准：Visual Studio 命令使用单个 MSBuild 节点与按内存计算的
MTT 进程数。CMake 生成工程保留缓存层参数：项目数为预设的 `jobs`，每个项目内的源码数为
`SNOWDESKTOP_COMPILE_JOBS`；后者默认使用逻辑处理器数的一半，最少 1、最多 8。
这些缓存值用于旧请求或明确的诊断，不代表标准入口的总并行。可在实际使用的 `CMakePresets.json` preset 的
`cacheVariables` 中声明 `SNOWDESKTOP_COMPILE_JOBS`，再走受保护的标准入口；修改配置输入仍须
登记/claim。共享输出不直接运行未持租约的 `cmake --preset`；诊断参数实验使用独立输出目录。

Debug 构建使用 debug preset 和 `scripts\build_debug.bat`，默认采用相同的资源保护。
旧的无预算路径中项目数与项目内编译数可能相乘；比较构建耗时时应固定源码输入并记录实际命令与额度。

`SNOWDESKTOP_BUILD_TOOL_JOBS` 是 CMake 缓存层的跨 MSBuild MultiToolTask 进程预算，默认 `0`；
标准入口另外通过单次命令设置 Run 的进程预算，不受该缓存缺省值关闭。
Visual Studio/MSVC 下可在本地配置预设的 `cacheVariables` 中指定正整数（最多 65536），由生产 CMake
为全部目标统一设置 `UseMultiToolTask`、`EnforceProcessCountAcrossBuilds` 和 `MultiProcMaxCount`。
与已声明的 `CMAKE_VS_GLOBALS` 冲突时配置失败，不静默覆盖。它约束支持 MultiToolTask 的构建工具，
不能替代 CTest 或整个 Run 的 CPU/内存准入预算。默认采用仍须经过固定宿主候选的墙钟、内存与失败对比。

测试按使用场景分层：日常改动优先用 `name <regex>` 或 `label <regex>` 运行最小充分集合；
`core` 只运行核心测试；`fast` 运行除 `integration` 外的测试；显式 `full` 运行完整自动测试集合。
无参数只显示用法，不配置、构建或执行测试；直接调用 PowerShell 测试入口而未指定模式时只列清单。
这些自动模式与对应 CTest 预设都排除 `manual` 手动诊断。当前文件操作行为测试及覆盖边界见
[核心拖放行为矩阵](../.agents/rules/validation.md#核心拖放矩阵)；外部 Shell 兼容性与阻塞场景按实际问题定向验证。
`name` / `label` 的显式筛选可以包含手动条目，`list` 会显示全部条目及标签。
直接使用 CTest 时，`tests` 是自动全量，`all-tests` 包含手动诊断；自动全量通过不代表手动条目已执行。
筛选参数是 CTest 正则表达式。跨模块、公共 API、异步和基础设施改动也按调用链与依赖选择相关项目；
原生 Visual Studio 定向构建先读取生成的 `ProjectReference` 图，合并已包含在其他所选目标中的构建入口。
只有本次 Run 的 MSBuild 记录确认相应 Release/x64 `Build` 成功，才省去依赖目标的单独调用；
条件引用、未知生成器、图不完整或循环保持原清单；缺少实际完成记录时恢复完整原清单顺序，
让显式依赖更新之后的父目标也重新检查链接，兼容项目关闭引用构建的情况。
全部所选 CTest 用例仍照常执行，不复用旧测试结果，也不省略原共享输出许可和资源预算。
普通交付、Pull Request 合入和缺少旧全量基线不自动要求全量。全量只用于最终发布候选、用户明确
要求，或有具体证据且经依赖分析仍无法界定充分定向集合的整体覆盖需求；启动前说明必要性。

`scripts\widget-dev.bat` 需要先构建一次宿主。新增开发候选后，打开组件设置或右键
“添加组件”菜单即可重新发现组件，无需重启；`-RestartHost` 仍可显式重启宿主。
新发现且验证通过的开发 UUID 默认激活，已保存的停用选择保持不变；敏感权限仍需授权。
之后修改 `main.lua`、清单、本地化、模块或资源文件，只需保存即可同步；
候选处于激活状态时会触发事务式热重载。

`scripts\steam-dev.bat` 需要 SDK-enabled Release 构建及正在运行、已登录且拥有
SnowDesktop 开发许可的 Steam 客户端。脚本从 `packaging\steam-identity.json`
读取正式 App ID，只在 `.build\Release\` 临时创建 `steam_appid.txt`；若该文件原本
存在则校验但不删除。正式 Steam 包始终拒绝携带此开发文件。

`scripts\steam_local_deploy.ps1` 不修改 Steam 的 appmanifest、depot 或正式
`distribution`。默认仅显示将要写入的位置；显式增加 `-Apply` 后才通过 staging 和
SHA-256 校验写入 `<Steam安装根>\.snowdesktop\dev\<build-id>`。开发数据使用同一
Steam 安装根内的 `.snowdesktop\dev-data\<profile-id>`，但部署动作本身不会创建数据，
也不会接管生产自启动。该入口用于调试部署身份，不能冒充 Steam 客户端安装或更新。
输入必须是解压后的干净发行载荷；不要直接传 `.build\Release`，因为构建目录可能包含
当前用户的 `data`，部署器会拒绝把用户数据或部署状态复制进开发 runtime。缺少
Steamworks SDK 时，可先用 `package_release.ps1 -SkipBuild -Development` 生成携带版
ZIP，解压到独立临时目录后再作为 `-PayloadDirectory`。

SteamPipe 操作需要将 `SNOWDESKTOP_STEAMCMD_PATH` 指向 `steamcmd.exe`，并在
`SNOWDESKTOP_STEAM_BUILD_ACCOUNT` 中提供仅具备所需应用权限的构建账号名。脚本不接受
密码、Steam Guard 代码或分支密码；先人工运行一次 SteamCMD 完成登录与 Steam Guard，
之后自动化只使用 SteamCMD 自身缓存的登录状态，并关闭密码提示。`steam-preview` 使用
SteamPipe 的 Preview 模式，不上传 depot 内容，也不改变任何分支；`steam-upload-dev`
只能上传并 `SetLive` 到 `packaging\steam-pipe.json` 中的私有开发分支；
`steam-upload-public` 只能上传并 `SetLive` 到配置中精确命名为 `public` 的公开分支。
两种上传都必须分别确认当前版本和对应分支名，开发上传不能借此指向公开分支。

组件创建流程位于 SnowDesktop 主程序的“组件开发工具”页。该页可将开放 Agent
Skill 一键同步到共享目录及 Codex、Claude Code、Cursor、GitHub Copilot、Gemini
CLI 的兼容目录；每份 Skill 自带 `bin\snowwidget.exe`，并提供 `capabilities`、
`api-contract`、`validate` 与 `pack` 命令。创意工坊管理器只处理 Steam 发布，并且默认只发现
`.build\Release\data\widgets\dev` 中的开发组件，不读取内置组件；因此仅进入 Steam 载荷，
携带版和 MSIX 均不分发该管理器。

发布流程的完整说明见 `packaging\README.md`。

## 构建环境诊断与启动恢复

协作流程由通用协调器维护，CLI、看板和 DSH 等适配器共享任务、执行权、批次与证据。适配器只补充所在环境的面板、写入拦截、通知和调用能力。效率与 token 成本问题统一记入[协作反馈](#协作反馈)，反馈义务见 [AGENTS.md](../AGENTS.md#任务与协作)。

```bat
scripts\build.bat diagnose
scripts\build.bat diagnose -Help
scripts\build.bat status MY_TASK -Compact
```

`diagnose` 在**当前调用上下文**分别探测协调目录、公共 Git 执行额度目录的写权限和标准持久子进程启动。尚未初始化额度目录时探测其父目录。探针使用唯一临时文件，不修改现有锁、Task 或 ACL。返回 0 表示三个探测通过，返回 2 附失败原因和下一步。Run 尚未分配时，批次失败回执也保留提交进程的诊断。各项结果仅适用于原调用上下文。

目录拒写时先区分沙箱 writable roots 与实际文件权限。完整权限上下文成功而 confined 调用失败时，应修正调用环境的目录放行；ACL 修复后仍须重试原 confined 操作，不能依据外部写入成功认定恢复。生成目录不可写时提示使用已获授权的完整权限上下文或外部终端，不自动改变用户 ACL。

父 Job 拒绝 `CREATE_BREAKAWAY_FROM_JOB` 时，原请求保留为 `start-failed`，不自动退化成依附聊天的执行。用允许持久启动的调用上下文重新诊断；支持的适配器可显式调用通用 `ready`，从其 Host 启动标准后台等待者。DSH 对应 `snow_collaboration action=ready`，仍需先 begin/claim/plan，且明确选择后台模式；Host 自身受同一 Job 限制时仍会失败。外部终端继续时也复用同一协调状态、租约和日志。

启动失败的 Run 与共同结果回执提供 `recovery`。原批次已退役时：先修复启动环境，再 `begin ID`，保存**新** batchId/editRevision，审阅后 `claim ... -AdoptExistingChanges`，重新 plan 和 ready-and-wait。DSH 重开也须显式 begin，不能沿用旧编辑许可。源码未变且冻结 checkpoint 仍匹配时，原**旧**批次/修订仍可 commit；这不等于重跑构建或验证通过。各参与者不为同一失败重复提交新候选，先核对是否已有共同续修或活动 Run。

### 预览与本地化诊断

`preview.bat` 在启动前输出实际程序路径、版本、修改时间和 SHA-256。`-DryRun` 仅显示实参和可用的文件身份。默认程序较旧时先对照对应 Run，再用 `-Executable` 选定已有文件。

```bat
scripts\preview.bat -Help
scripts\preview.bat native -Component control-panel -Out .codex-probes\control-panel -Appearance dark
scripts\preview.bat settings -Page all -Out .codex-probes\settings -Appearance light -State collapsed
scripts\preview.bat settings -State navigation -Page "appearance-theme,theme-manager+general" -Out .codex-probes\navigation
scripts\preview.bat native -Out .codex-probes\argv -DryRun
scripts\preview.bat localization
```

包装入口使用命名参数，将空背景、主题等参数原样传入现有预览协议；PowerShell 7 使用 `ProcessStartInfo.ArgumentList`，5.1 使用对应 Windows argv 转义。`-Help` 列出支持项，`-DryRun` 只显示 EXE 和实际参数数组。默认复用本检出 `.build/Release` 中已有应用或 `tests/SnowDesktopLocalizationContractTests.exe`；`-Executable` 可选取已验证匹配的候选运行文件。缺少产物时报错，不自动编译。预览使用隔离示例数据，不能替代桌面视觉与交互实测。

`-State navigation` 在离屏设置预览中从常规页开始，按 `-Page` 中的左栏条目 Tag 设置 WinUI 选中项，不发送鼠标或键盘输入。逗号分隔各次观察，`+` 表示在同一轮消息处理内连续改选。`navigation.tsv` 记录每次选中调用开始后的时间、UI 线程累计 CPU 时间、当前路由和选中项、XAML 渲染事件与帧耗时（均为毫秒）。`scaleProgress` 是原生选中条缩放动画控制器可读时返回的进度，缺失时记为 -1。预览使用示例快照，时序不包括宿主通信，XAML 渲染事件不代表屏幕实际呈现的每一帧。

## 本地执行权与通用终端

普通 Release、Debug、测试入口（包括会先配置的 `list`）和
`powershell.exe -NoProfile -File scripts/build_entry.ps1 -Action ide [-Configuration Debug] [-Targets target]`
共用本地 `state.lock/build.lock`。先取得执行权，再按实际输出路径进行预检、配置、编译或整理；活动 editing、
冻结批次或独占产物租约存在时返回 2，带批次/阶段/参与者摘要，不停止应用。
协调器冻结后的子进程使用绑定存活 owner、启动时间、进程祖先、批次身份及独占租约的凭据。
任意设置环境变量、旧凭据或另一进程的凭据均不能绕过；普通入口期间新 begin 也不能登记编辑。
凭据不是对同一用户恶意改写状态的安全边界。子进程只在本入口的私有 Windows Job 内运行，
入口退出会收尾其自建进程，不能连带用户应用。

CMake 配置和重新生成的原生 IDE 目标对 `.build/.build_debug` 检查上述凭据；共享目录的 IDE 外部
构建命令用 `build_entry.ps1 -Action ide`。此前已生成且未重新配置的项目不含新检查，不能被热升级
追溯保护。直接 CMake 的独立输出目录仍可用于诊断，不能冒充标准 `scripts/build.bat` 发布验证，
也不能自行写入共享 runtime/data。已经运行的旧脚本同样不会追溯升级；接入前核对旧构建已停止。
CI 使用相同入口，独立 checkout 不依赖 Codex。

流程不需要 Codex 会话 ID、消息工具或唤醒 API。CMD、PowerShell 5.1、pwsh、IDE、其他 Agent 和 CI
读取同一份本地 JSON、日志、覆盖和退出码。`status` 是无创建目录/锁/服务的原子只读观察，
缺少状态输出无活动批次，损坏/不可读状态明确失败；执行记录可能是历史，不能当作活跃证明。
看板为本机独立只读服务；写/执行协作入口沿用自动确保策略，`status` 不启动它。
自动确保也先探测 Python，探测最多五秒、看板启动助手最多十二秒；不可用时基础协调继续。
watch/resource 不可用时返回 2 并给出基础 PowerShell 路径，不启动不可用别名或假报增强已执行。

当前状态统一读协调器。无需发消息询问谁开了批次、复述已有计划/哈希或确认不变状态；仅具体
文件冲突、依赖改变、失败责任交接或需要决策时通信，注明 batch/revision/issue 和新证据。
这个规则减少可省往返，不禁止 Agent 自由发言；已有样本不足以证明消息风暴。无通信工具时
只持久化 `issue` 供人工读取，不声称已通知，也不等待无法发生的 API 唤醒。

异常恢复先检查状态、日志和差异，确认指定编辑者/执行者停止后用
`recover ID -Batch B -ConfirmStopped -Reason ...`；冻结批次恢复省略 ID。
活/未知 owner 或仍持租约均拒绝恢复。超时/陈旧年龄不自动完成、清登记、抢锁或重跑。
不可变 `<batch>.json`、计划、输入、覆盖、日志保留在 `.build/collaboration`。
结果先持久化再退役；中断收尾用显式 recover，不覆盖结果。

v1 活动批次继续使用原 `begin/finish/status/recover` 合同；v2 必须带最新修订号，见下文。
不删除活动登记迁移。`status -Batch` 仅是历史观察；`finish/wait` 复用通过还核对内容摘要和已记录
二进制。源码起止摘要只发现端点差异，不能证明中途没有改后恢复或外部 SDK/缓存没有变化。
无需编译的定向补测可以直接运行匹配的既有程序，先确认输入/产物对应并隔离日志与外部资源；
不能用默认先配置/构建的 test 入口代替纯执行补测。

## 阶段与资源观测

自动看板确保先核对本检出的实例回执和有界 loopback 健康响应；已匹配时不再探测或启动 Python。
没有看板管理入口的隔离夹具跳过这项可选能力，不影响基本协调。服务正常启动后记录本检出的
首选端口，后续写/执行入口沿用；主工作区和隔离检出可分别选择端口，status 保持只读。
身份不同、服务停止或偏好无效时不视作健康，不关闭未知监听者；管理和寿命边界见
`tools/build-dashboard/README.md`。

标准 Release、Debug、IDE 与测试入口复用 `build_command.ps1` / `build_telemetry.ps1`。
配置、目标构建、整理和测试执行分别记录单调时钟区间；Run 的排队与管线也有独立区间。
首次观察到 shared-output busy 至取得执行权或原因变化的区间保存在 `waitIntervals`，包含重试和退避，
不冒充操作系统锁内部的阻塞时间。观察者关闭仍不取消 Run。
普通 Run 持有输出租约期间，`begin` 与失败续修也不能新建或重开编辑授权；调查登记继续可用。
被拒请求没有修改源文件或撤销任务，运行释放租约后重新调用原请求。此检查与普通入口的租约获取共用
短时元数据事务，保持“有编辑者时不开始执行”和“执行中不授予编辑权”两个方向一致。

Visual Studio 生成器从该输出的 `CMakeCache.txt` 确定实际 VS 实例，使用其 Framework 程序集和本机
Framework C# 编译器生成 `build_msbuild_logger.cs`。缓存绑定源码、引用、编译器及 DLL 哈希；不下载工具。
每个 MSBuild logger 初始化都有独立的 `<run>.msbuild.*.jsonl`，避免 CMake 多目标重用参数造成覆盖。
事件只保留任务身份、项目名、区间和计数，不持久化完整命令行、环境或任意任务参数。

CL/Link/Lib、XAML 及自定义构建分别显示真实任务区间。`elapsedSeconds` 使用中央 logger 的单调事件接收计时，
`sourceUtc/sourceElapsedSeconds` 另保留源事件时间；并行区间和各层管线不能直接相加当作墙钟总时长。
编译数为实际 CL 命令中已发起的源文件单元，支持有界响应文件展开；不以项目声明的候选 Sources 数代替。
失败编译仍属于已发起单元，未知投影、未结束任务、未采集或达到预算分别保留，不能显示成成功或零工作。

Job CPU、峰值 Job 内存、进程与 I/O 来自该 Run 私有 Job 的采样。网页和 DSH 悬窗通过同一只读快照显示
普通 Run 与批次关联 Run、等待、阶段、资源和日志。记录先验证请求/结果的根目录、ID、nonce；不公开执行凭据。

### 测试证据与人工验收

计划使用桌面输入的实测可在 `acceptance-start` 同时指定 `-DesktopInputPid PID -DesktopProfile daily|debug|isolated`，文件包含 `SnowDesktop.exe`。先用产品控制接口核实当前环境和屏幕，再按实际环境填写。协调器核对进程、完整性、会话与运行程序摘要，按本检出和 Windows 会话互斥。用 `acceptance-list` 或看板的人工验收查看占用。通过前再核对原进程；切换实例后记录中断或取消，再重新绑定。实际输入、录屏仍由内置接口开始和结束，结束后完成或取消验收。未接入此登记的输入仍受产品保护。

需要启动隔离副本时，用 PowerShell 执行 `. ./scripts/build_activate.ps1` 后调用 `Start-ActivatedApplication -Executable PATH -Arguments ARGS -ControlPid PID -TimeoutSeconds 15`。控制端默认当前进程，须与宿主处于相同会话和完整性级别。超时后可能延迟启动，先核对原路径和身份，不重复启动。正式安装、恢复继续由激活事务负责。

批次结果的 `evidence.tests` 逐条保存测试结果、原始尝试/报告哈希、请求任务、候选输入、测试二进制、
CTest 命令/属性摘要和执行环境摘要。采集在目标生成后、测试执行前完成；缺少数据保持 incomplete。
输入修正后的补验属于新的尝试，原失败记录不覆盖。`build.bat evidence-list ID -Batch B` 只读查询。
耗时取对应尝试的原始 JUnit 报告；运行器退出码保存在 `runnerExitCode`，未知的单测进程退出码保持空，
不能因整轮失败而把同轮已通过单测记成退出失败。报告哈希与每次耗时均保留。
当前环境摘要绑定已解析工具、缓存/预设及明确环境字段，但外部 SDK 和语义依赖尚未闭合，
`reuseAllowed=false`，不能据此自动跨候选省略测试；普通独立 Run 的逐条索引和去重仍待接入。

人工验收独立于构建与测试。先读取当前任务修订。验收写入使用最新 `TaskRevision`，未结束的验收须先完成或取消，再关闭 Task。

第4版批次已知需要等待人工验收时，可在原有 `plan` 命令附加 `-AcceptanceRetentionHours 1..168`，
例如 `-AcceptanceRetentionHours 48`。窗口从对应 Run 通过并完成时起算，只保护该计划绑定的保存产物。
保存产物的验收开始后，本任务的计划保留转为进行中记录的 24 小时期限。完成或取消即释放该记录的保留，
其他参与者的保留分别计算。到期的产物由后续正常清理处理。候选、需求修订和所选文件的校验仍按原流程执行。
模块的 `-Suites none -TemporaryVerification` 仍生成产品，可声明保留。纯豁免或仅引用既有证据、没有导出运行文件的 Run 无新增产物。
升级前已冻结的运行器副本继续执行原清理策略，新保留机制以运行器采用本版脚本为准。

```bat
scripts\build.bat acceptance-start ID -Batch B -Revision R -TaskRevision T -AcceptanceCriterion "原始样本出现预期结果" -Files .build/Release/SnowDesktop.exe
scripts\build.bat acceptance-start ID -CandidateRun RUN -TaskRevision T -AcceptanceCriterion "原始样本出现预期结果" -Files SnowDesktop.exe
scripts\build.bat acceptance-list ID -Batch B
scripts\build.bat acceptance-complete ID -TaskRevision T -AcceptanceId A -AcceptanceOutcome passed -Reporter user -Reference "实际反馈或证据位置" -Notes "原始样本、观察步骤和结果"
scripts\build.bat acceptance-record ID -SourceTask ORIGINAL -Batch B -Revision R -TaskRevision T -Files SnowDesktop.exe -AcceptanceCriterion "实际条件" -Reporter user -Reference "实际反馈" -Notes "观察步骤和结论"
scripts\build.bat acceptance-commit ID -TaskRevision T -AcceptanceId A -MessageFile C:\Temp\verified.txt
```

开始时要求候选已通过且输入稳定、任务需求修订一致，运行文件须属于该候选的输入、已记录构建输出或测试输出。
旧格式缺少需求关联、未验证的现有输出以及路径链接均不推断为可验收候选。文件关联表示可核对的文件身份，
实际进程加载与可见行为仍由观察和引用证明，不能仅凭文件哈希宣称实机通过。
独立候选 Run 使用 `-CandidateRun`，不填写批次或编辑修订。运行文件的 `-Files` 相对该 Run 保存的 runtime 目录填写，例如 `SnowDesktop.exe`；此入口不接受运行文件的绝对路径或 `.build/Release/` 前缀。未匹配的路径须为原快照中仍存在的源码输入，按仓库相对路径核对内容对象与实际加载源文件。验收结束再次核对所选源码，源码改变则拒绝通过；无关源码变化不影响所选文件。链接、快照外文件及缺失对象不允许用于验收，不把源码输入标成测试输出。
第4版批次验收用 `-Batch/-Revision` 绑定实际成员和需求修订，兼容识别 `.build/Release/` 前缀。`-CandidateRun` 指向共同 Run 时会解析同一成员检查点，找不到时提示批次入口。
原工作区可以继续编辑，第1～3版批次原有的当前输入核对保持不变。
它要求提交时保存的需求修订及通过且输入稳定的运行记录，核对 Run、快照、清单和逐文件哈希；
旧 Run 缺少关联时明确拒绝。`test-files` 只表示所选测试输出，不表示完整产品或运行依赖已经闭合。
完成时重新核对产物与需求修订；批次验收另核对原工作区输入，Run 验收核对保存的快照和程序，
允许原工作区继续开发。产物或需求变化后不能登记 pass，可如实记录 failed/cancelled，再准备新候选。
反馈来源为 user 或 agent，须记录真实观察；已完成记录不可改写，结果不改动原构建/测试结论，也不表示发布。
区间使用同一系统启动周期内的 QPC 单调计数；UTC 只用于显示，跨重启或无法取得时钟身份时明确未记录耗时。
参见 [Windows 高精度计时说明](https://learn.microsoft.com/en-us/windows/win32/sysinfo/acquiring-high-resolution-time-stamps)。
事后收到验收反馈可用 `acceptance-record` 登记。可省略 `-SourceTask` 使用当前任务，也可指定通过 `task-new` 连续关系追溯的已完成前序任务。回执保存候选原需求和引用，持续时间标记 `unknown-start`。无文件差异的通过或失败记录用 `acceptance-commit` 保存，消息首行使用 `verify`，自动附验收 ID，重试返回原提交。

有回收凭证且原运行文件已删除时，补录核对归档清单。共同批次失败但输入稳定、产品与该成员检查均通过时，也可按原成员补录。两者只保留 `reported` 与 `reportedOutcome`，不生成通过证明，不改变整批结论，不可用于 `acceptance-commit`。缺少回收凭证、存留文件已改动或候选绑定失效时仍拒绝。

含重定向符、引号的原话用 `-TextFile <UTF-8 JSON 文件>` 传入，文件放在任务临时目录。对象可含 `Reference`、`Notes`、`AcceptanceCriterion`。任务阶段或关闭可用同一参数传 `Progress`、`Blocker`。每个字段只提供一次。
只读看板与悬浮窗分别展示逐条测试证据和人工验收。
观测文件每 Run 的读取预算为 4 MiB / 100 文件，超限保留原始记录并报告不可用；界面任务区间只显示最近80项，标注省略数。
观测能力本身不构成提速证明，性能比较仍需相同输入、工具链、缓存和外部负载下的独立基线。

## 耦合运行性能调试

原生 MSVC 构建默认复用 WebP SIMD 编译探测。缓存绑定编译/链接工具、配置及选项、环境中的工具链身份和
探测头文件及构建规则内容；默认与附加标志分别记录。头文件或编译参数变化会重新编译探测程序。自定义工具链、
检查模块、标准包含目录、导入库或额外链接配置保留上游检查。`-DSNOWDESKTOP_CACHE_WEBP_PROBES=OFF` 可用于同输入的无缓存对照。
这只省去重复的能力探测，不跳过 CMake 配置、共享执行权检查或测试选择。

`profile.bat` 是默认关闭的性能采集入口。`status` 查询当前宿主能力，
`capture -Seconds 60` 采集并生成 JSON/CSV，`start` / `stop -Session ...`
支持异步自动化控制，`report` / `compare` 支持离线分析。

已安装本机按需任务 `SnowDesktop-GPU-Trace` 时，可在普通终端运行
`schtasks /run /tn SnowDesktop-GPU-Trace`，用 WPR 同时记录 20 秒 CPU 采样与 GPU 队列。
任务没有定时触发器。读取 `%ProgramData%\SnowDesktop GPU Trace\state.json`，
待本次新 `id` 的 `phase` 为 `completed` 后，将同目录的 `latest.etl` 复制到本次任务的
`.codex-probes/` 目录，用 WPA 或 GPUView 按宿主 PID 分析。再次运行会轮换最近两份 ETL。
ETL 包含同一录制窗口内的系统活动；应用内的组件、绘制和提交范围由 `profile.bat` 同步采集。

### 独立宿主动画测试

在已生成 Release 后，用 PowerShell 7 运行。每次选择一个新输出目录，默认保存在 `.codex-probes/`。
夹具进程生成固定集合、Dock、Lua 面板和最小化源窗口，使用独立数据目录与逻辑输入。

```powershell
./scripts/test_animations.ps1 -PlanOnly -OutputDirectory .codex-probes/animation-plan
./scripts/test_animations.ps1 -PlanPath .codex-probes/animation-plan/plan.json -Offline
./scripts/test_animations.ps1 -Scenarios dock-hover,popup-resize,navigation-dock-genie,window-attraction -Repeats 4 -Offline
```

完整计划由宿主生成，列出可选场景、效果和重复次数。用同一份计划、显示设置和预热条件复测候选版本，
可通过 `-ExecutablePath` 指定候选运行文件。结果目录包含计划、各动作的触发与状态回执、Perfetto 原始追踪、
分析报告和 `animation-pacing.csv`。CSV 的 P95、最长间隔和超期来自宿主 UI 调度轨道。
走原生合成动画的动作可以有状态回执而无 UI 逐帧样本。共享提交计数覆盖动作时间窗，包含同一夹具内的其他提交。
显示器合成时钟由 Perfetto 报告单列，作为显示节奏参考。实体屏的透明度和流畅观感仍按实际产品入口验收。

## 协作协议 v2：登记、计划与阻塞等待

`begin` 在独立执行持有输出锁时等待。短时 Git 占用期间先释放状态锁，恢复后再检查登记、修订及归属。超时可用 `-WaitSeconds` 控制。替换认领后仍有本任务的修改留在范围外时会提醒。语言提交只在获取 Git 锁和状态锁时分别等待至多 5 秒，拿锁后重新核对登记和回执。

需执行的计划会在冻结前核对实际提交进程的工具链与执行额度锁。拒写时先用 `diagnose` 核对调用环境，再从匹配的可写终端按原批次和修订续等。权重提示参考本机已配置的 CTest 清单，最终按候选清单准入。成员需求不匹配时按提示更新对应计划。

普通宿主批次遇到未提交的独立社区组件改动时，固定 `developer_assets/workshop_widgets` 的已提交 Git 树，身份记在 `communityTree`。显式把组件路径列入计划输入、独立组件检查和本地预览仍读取工作版本。原始工作区文件不会被替换。

候选切换或观察环境改变后，`wait` 保留原结论和路径，当前输入无法确认时另报 `observationError`，原通过批次的观察退出码为 5。`recover` 默认精简，`-FullResult` 读取原对象。已关闭的空文档登记只允许按原修订显式撤回，须已通过检查、没有认领、语言键、续修义务或独立结果。

冻结时小范围认领保存逐文件摘要。提交只比较请求范围，已交接或变化的路径仍会拒绝。老检查点及超过 512 项的范围继续整体核对。未重开编辑的续修成员可沿用原检查点保存未变文件，原归属顺序仍有效。

宿主参与范围先按[根规则](../AGENTS.md#任务与协作)选择。以下 `begin/claim/plan/ready/commit` 流程用于 `host` 任务；`independent` 任务只维护 Task，见[宿主参与与独立任务](#宿主参与与独立任务)。

`begin` 返回 `batchId` 与 `editRevision`。宿主任务开始写文件前登记；各对话使用独立 ID。
`claim` 用同一状态锁检查路径及父目录冲突，不会解决同文件的修改合并。默认整组替换 `ownedFiles`；`-Add` 追加并保留已有集合。回执的 `claimMode` 与完整 `ownedFiles` 说明本次结果。新增脏路径必须先审阅，再显式 `-AdoptExistingChanges`；已持有路径的自身修改不要求重复接手。没有声明的老参与者会显示为未确定所有权。

```bat
scripts\build.bat begin task-a
scripts\build.bat claim task-a -Batch <batchId> -Revision <editRevision> -Files src/my_module.cpp,tests/my_module_tests.cpp
scripts\build.bat claim task-a -Batch <batchId> -Revision <editRevision> -Add -Files src/another_module.cpp
scripts\build.bat plan task-a -Batch <batchId> -Revision <editRevision> -Scope module -Suites selected -Tests my_module -Inputs src/my_module.cpp,tests/my_module_tests.cpp -Reason "reviewed independent module; dependency mapping to my_module"
scripts\build.bat ready-and-wait task-a -Batch <batchId> -Revision <editRevision>
scripts\build.bat status -Batch <batchId>
scripts\build.bat wait task-a -Batch <batchId> -Revision <editRevision>
```

Legacy process-action options apply only when the build actually overwrites an occupied
runtime directory. After verifying the output path and process identity, the execution owner
may use `scripts\build.bat --close-application` or `ready-and-wait -CloseApplication`
to close identified application owners only. Existing or newly observed Explorer Hook owners,
and unknown owners, stop that operation; it never terminates or restarts Explorer.
The option is mutually exclusive with `--reload-shell` / `-ReloadShell`.
Current protocol-v4 candidate compilation does not require these options or a manual
application exit. Updating the originating checkout after a successful full Release product
build is a separate activation step that gracefully exits and restores an already running host.

示例测试名必须替换为 `scripts\test.bat list` 的实际名称。`ready-and-wait` 默认在原工具进程中标记就绪、执行计划中的轻量检查、等待屏障和共同结果；不依赖 Python 或隐藏后台启动。工具 yield 后续等同一 session。`wait` 仅观察；兼容 `finish -AutoCheck` 使用同一执行路径。`ready` 仅为明确选择的后台模式：同修订存活 worker 复用，启动失败保留 pending 登记、报告 unavailable 和前台接管命令，不假报已运行。Windows PowerShell 路径按系统目录解析，pwsh 调用可用。

CLI 的 `ready-and-wait/finish/wait` 默认返回精简回执，包含批次、Run、产品构建、激活、测试计数、失败名称和原件路径，并保留原退出码。产品构建失败时回执指向实际产品日志。带 Task 或批次的 `status` 以及 `run status/wait` 也默认精简。需要原对象时加 `-FullResult`。直接调用 PowerShell 实现保留旧输出，可用 `-Compact` 选择摘要。`task-list -Files a,b` 可查询最多 512 个指定路径的差异归属及认领。用 `task-list ID [-Batch B]` 查看该成员的完整认领和已释放路径。`watch wait` 默认显示终态和原件路径，`--full-result` 可嵌入原回执。

成员就绪检查按声明路径读取已跟踪与未跟踪文件，再检查补丁空白、PowerShell 和指定 JSON 语法。实际构建或测试前，协调器在成员都就绪后核对完整工作树差异。普通计划保存显式工具链选择的摘要，提交上下文不符时显示字段名，请从匹配的等待进程继续。源码相同的已有产品或续修父批次会在冻结时给出一次提示，计划仍按原要求执行。

```bat
scripts\build.bat check task-a -Batch <batchId> -Revision <editRevision>
scripts\build.bat begin task-a
rem begin 成功返回后才能修复文件；使用新 editRevision 重报 plan，再 ready
```

检查输入、编辑修订及 operationId 一起持久化。失败、中断、待执行或失效的检查挡住冻结；异常退出不会当作通过。`check` 可显式重试已退出检查的只读评估；需要写入时先 `begin` 原子重开。旧进程或旧修订命令无权标记新编辑完成；重开后旧计划与证据失效。检查结束与冻结都核对输入，范围中的内容变化需要重开/更新计划；不自动把编辑者的异常退出变成完成。

测试计划接受 `full/core/fast/tools/selected/none` 与字面 CTest 名称，拒绝 shell/regex。所有 scope 均可按实际依赖选择相关项目，`unknown/public/infrastructure` 不自动升级全量；文件夹名称本身不是依赖分析。每份计划必须有 `Inputs` 和 `Reason`，说明依赖映射或豁免依据；全量须显式声明 `-Suites full` 并在理由中说明符合 AGENTS 的整体覆盖需求。未声明计划的 ready/finish 会保留 editing 并报错，遗漏 Suites 默认 selected 且必须提供 Tests，不启动全量。`full/core/fast` 排除 tools、manual 和 temporary；现有工具测试已移除，新计划拒绝 `-Suites tools`，旧计划字段与历史记录保留兼容读取。显式声明的现有 manual 仍执行。文档、独立组件或工具可按现有规则 `-Suites none`；这会报告 `skipped/not-required`，不声称宿主通过。空集合、未知名称、失败、跳过或未运行不算通过。源码依赖关系与全量必要性仍需要人/Agent 审阅，脚本不自动推导 C++ 依赖或判断自然语言理由。

冻结时合并、去重并持久化 `<batch>.plan.json`，之后不可改写；`coverage.json` 记录每个任务请求、实际覆盖、失败和执行前测试二进制 SHA-256。覆盖关联不是缺陷责任认定。源码摘要 v2 按文件内容计算，HEAD 作为元数据，不因只改变提交身份而失效。结果另记实际构建阶段及可观测输出二进制身份。端点身份检查不能排除构建途中改动后恢复、外部 SDK 或未登记写入者。

第4版批次的所有要求均明确豁免宿主构建和测试时，在检查、需求修订及输入核对通过后直接归档 `skipped/not-required`。
这种空计划只使用协调状态事务和原有 Git 协作检查，无需取得构建租约、复制候选或启动执行器。

宿主 `module` 和 `public` 计划可用 `-TemporaryVerification "验证入口、输入和观察条件"` 同时记录独立临时观察与既有测试。用 `-Suites selected -Tests 名称` 保留定向集合，确实豁免时用 `-Suites none` 并在 `-Reason` 记录依据。观察文字随计划保存，执行器不会把它当作命令，也不会因测试通过就判定观察已完成。产品与正式测试都需要时，新候选以测试预设配置产品，以同 Run、计划哈希、缓存及 CTest 清单核对后复用该次配置。

第4版批次中，`docs`、`component` 或 `tool` 的 `none` 计划可以显式加 `-Independent`。
此选项用于已经核对可独立完成的宿主参与任务。`-Inputs` 必须覆盖自己的认领路径和这次检查需要读取的文件。
例如只更新协作手册时可用 `plan ID -Batch B -Revision R -Scope docs -Suites none -Inputs scripts/README.md -Reason "仅更新协作手册" -Independent`。
轻量检查限定在声明路径。检查通过后，协调器在状态事务中重核输入摘要、需求和编辑修订，
并比较输入与其他成员认领的写入范围。其他编辑者未认领、路径重叠、涉及共享语言文件或存在续修义务时保留共同屏障。
需要编译或运行测试的计划仍共同冻结。当前候选捕获全树，认领路径分离本身无法证明构建依赖闭合。

提前完成会保存只属于该成员的 `skipped/not-required` 回执，并带 `resultScope=participant`。
`ready-and-wait`、`wait`、`watch` 和 `commit` 继续使用原批次与修订；查询历史回执可用 `status ID -Batch B -Revision R`。
该成员完成 Git 保存后可以关闭 Task。其余成员保留原登记并继续编辑或提交，后续共同结果只承担仍待验证的计划。
独立计划进入就绪时仍允许新成员加入尚未封口的编辑窗口。普通计划遵守前述限时接纳规则。
重新编辑使用原 Task 执行 `begin`，保留早前修订的回执。这里的 `-Independent` 与 `task-open -HostParticipation independent` 分别表示批次内拆分和完全不参与宿主批次。

第4版批次全部就绪后捕获冻结输入，在独立编译槽中执行；原检出应用或 Hook 的占用不阻断候选，
不得因此提示用户先关闭软件或默认追加 `ReloadShell` / `CloseApplication`。构建成功后的本检出更新
按前述激活流程处理，编译、激活和测试结果分别报告。
只有仍使用旧第1～3版协议、确实覆盖已占用输出的批次，才在未显式请求进程处理时等待该输出释放；
执行者须核对路径和进程身份、取得执行权、告知实际副作用后再处理，无法核对身份的进程不得终止。
普通 `begin/status/check` 不会停止应用。

Git 提交使用协作事务租约与明确认领的路径，不把其他任务的暂存文件混进提交，也不 reset/stash：

```bat
scripts\build.bat commit task-a -Batch <batchId> -Revision <editRevision> -Files src/my_module.cpp,tests/my_module_tests.cpp -MessageFile C:\Temp\task-a-commit.txt
scripts\build.bat issue task-a -Batch <batchId> -Reason "Alpha failed; reproduction and logs reviewed" -Assignee task-b
scripts\build.bat issue task-b -Batch <batchId> -IssueId <issueId> -IssueState deferred -Assignee task-b -Reason "repair in next batch; old result retained"
```

同文件的修改按归属先后保存。先用 `commit ... -Files ...` 单独保存已完成路径，仍在编辑的成员可用 `claim ID -Batch B -Revision R -Files PATHS -ReleaseClaim` 交出已干净的精确认领，保留其他路径。接手者先重读再认领；不会自动合并同一文件中的不同函数。已交接及续修继承的只读检查过期时，活动提交者会在所有编辑结束后按最终输入补检。失败、显式声明发生变化时按提示处理，再用原批次和最新修订 `ready-and-wait`。普通 `wait` 只观察。

消息文件使用 UTF-8，并遵守双语提交规范。Git 租约只约束合作调用者；手动 Git、Git hook 自己的修改及同文件混合修改仍需协调。事务保存 parent/commit/实际路径和其他 index 条目稳定性；异常时保留证据，无回滚或覆盖用户修改。问题交接单独持久化，失败责任初始未分配；不得按测试请求者自动归责或重写冻结结果。

`-Files` 支持新目录及其嵌套文件。就绪时另存认领范围的内容摘要；同一批次/修订冻结或结束后，内容与归属均未变化时仍可执行上述 `commit`，只保存 Git，不重开编辑登记、不重复构建、不改原结果。文件变化、后续任务接手或缺少摘要的旧登记拒绝这个入口，须按新轮次审查认领。

`claim` 将源码责任保存在同一任务账本，后续任务明确认领时转移责任。`task-list.sourceChanges` 只读列出实际未提交文件及认领者，未认领文件显示空归属，不猜测作者。任务进入 `awaiting_input` 或 `completed` 前拒绝遗留属于自己的改动；`cancelled` 保留待处理路径，不自动提交、丢弃或清空。升级前和绕过登记的改动只能报告为未分配，不能据此自动提交。

旧 v1 批次仍可只读查询和显式恢复，`ready/check/plan` 拒绝并要求下一批启用。未冻结且缺少计划的旧登记也不会默认全量；确认所属操作已停止后，用既有 recover 流程保留证据并退出登记，再在新 v2 批次声明计划。已在运行的旧 PowerShell 使用启动时加载的逻辑，无法被新文件追溯升级。旧结果只能按其证据查询，不充当新协议验证；不要删除活动登记强行换协议。

看板由协作入口自动启动，地址和手动停启详见 [本地看板](../tools/build-dashboard/README.md)。


### 协作反馈

网页看板的「协作反馈」按问题展示当前结论、下一步、修订和证据。写入使用同一任务的 `feedback` 命令。登记和查询不需要加入构建批次。下例用占位的任务和编号说明调用方式，写入前按实际情况替换。

```bat
scripts\build.bat feedback list --query 状态锁
scripts\build.bat feedback list --status open --priority P1
scripts\build.bat feedback show CF-013
scripts\build.bat feedback add --task TASK_ID --source observed --area 文件与提交 --priority P2 --title "新问题的具体表现" --summary "触发条件和实际结果" --impact "增加的操作" --next "下一步要核对什么"
scripts\build.bat feedback close CF-123 --rev 1 --task TASK_ID --source code --summary "修复内容和边界" --proof "代码位置和检查结果" --check "下次遇到同类任务时由 Agent 核对的行为"
scripts\build.bat feedback reopen CF-123 --rev 2 --task TASK_ID --source code --summary "发现遗漏的入口" --next "补齐这个入口"
scripts\build.bat feedback repeat CF-123 --rev 3 --task TASK_ID --source observed --summary "再次出现时的现象" --next "核对本次和原场景的差异"
```

- 先搜再写。`list` 的 `counts` 是总数，`matched` 是本次命中数，可组合 `--query`、`--status`、`--area`、`--priority`。`show` 可读原记录、修订和引用。新增自动分配编号。更新和复发传当前 `rev`，发生冲突时重读同一条，保留其他任务的新证据。
- `--source report|code|observed` 分别表示反馈、源码核对、实际观察。按已有证据附 `--batch`、`--run`、`--commit`、`--proof` 和 `--impact`。保留原始错误应先移除凭据、个人路径和无关隐私。自由文本含重定向、引号等特殊字符时用 `--stdin`，通过标准输入提供单个 UTF-8 JSON 对象，键与长参数同名、值为单行文本，不与命令行字段重复。编号、操作和修订仍走命令行。
- 反馈只有 `open` 待处理和 `closed` 已关闭。明确还有修复工作或仍需手工绕过时保留 `--next`。处理完成用 `close`，附源码或实测依据 `--proof`。仅需后续现场复查的也关闭，用 `--check` 写明触发场景及判断方法，不把未复测写成通过。旧记录中的待验证归入已关闭，复查说明保留。
- Agent 在下一次相关操作时检索同类已关闭记录，按复查条件核对实际结果。通过时用 `update` 补证。发现遗漏用 `reopen`，再次发生用 `repeat`。两者都保留原编号及历次依据，只有 `repeat` 增加复发数。复查由 Agent 负责，无需用户验收，不为复查单独发起构建或切换正在使用的版本。
- P0 阻断交付或成果使用，P1 严重妨碍任务推进，P2 增加操作和理解成本。类别可选环境与权限、编译与复用、任务与等待、文件与提交、验收与诊断、打包与激活、看板与适配器、其他。
- 原始 49 项和共同验证保存在随仓库分发的 `scripts/collaboration_feedback.json`。历史归档保留原编号和原文行号，当前状态依据后续证据重评。新记录和修订保存在本机 `.build/collaboration/feedback/ledger.json`，独立短租约内检查修订并原子替换，上限 8 MiB。写入后自动[提交反馈备份](#开发分支上的数据备份)。状态文件和历史归档都不手改。

涉及本机路径和凭据的反馈在写入前按备份规则拒绝。过去已保存但因敏感字段未备份的末条事件，可由原任务执行 `feedback redact CF-NNN --rev N --task ID` 仅移除被拒字段，再用 `update` 补证。已备份记录不可改写。

### 静态审查记录

看板的[静态审查](../tools/build-dashboard/README.md#静态审查)按项目管理 SR 编号，覆盖代码与资源、静态诊断、结构与依赖、公共契约。扫描和预览只读。登记不触发构建。以下示例中的任务、路径、编号和修订均替换为实际值。

```bat
scripts\build.bat review import .codex-probes/TASK_ID/cleanup.json --task TASK_ID --dry-run
scripts\build.bat review import .codex-probes/TASK_ID/cleanup.json --task TASK_ID
scripts\build.bat review list --section structure --rule module-cycle
scripts\build.bat review list --status all --query src/winui --offset 0 --limit 25
scripts\build.bat review show SR-NNN
scripts\build.bat review decide SR-NNN --rev N --status accepted --task TASK_ID --reason "保留的具体原因" --proof "已核实的使用入口和位置"
```

- 输入为[按需静态审查](code-health.md#按需静态审查)的完整 JSON，可同时传多份报告。独立依赖检查用 `python -B scripts/code_health_architecture.py --json`，与 `structure` 共用记录。导入时可重复传 `--rule` 限定规则。先看 `--dry-run` 的新增、更新和沿用数量。拒绝未覆盖或计数不全的报告。单独的工程清单、SARIF 和比较摘要仅作核对依据。
- 以分区、规则、仓库相对路径和稳定标识匹配，缺少标识时用主题。行号只定位。相同证据沿用原决定，证据变化时沿用编号转为待复查，保留历史理由。未再列出时不自动改状态，先核对移除、重新接入、检查范围和工具结果。
- `list` 默认只查 `open` 待核实和 `recheck` 待复查。`--status` 还支持 `deferred` 暂缓、`accepted` 无需处理、`fixed` 已修复和 `all` 全部。初次导入为 `unrated` 未定级。按风险用 `--priority` 指定或筛选 `P0` 立即核查、`P1` 优先处理、`P2` 计划清理。决定需填写依据和当前修订。
- 同一单元逐条核实后，可用 `review decide-file 决定.json --task TASK_ID --dry-run` 预览，再去掉 `--dry-run` 一次保存。输入为 UTF-8 数组，每项含 `id`、`rev`、`status`、`reason`、`proof` 和可选 `priority`。重复编号或任一修订冲突时整组拒绝，重读后逐项复核。
- 原始报告留在忽略的任务目录。本机 `.build/collaboration/review/ledger.json` 仅记定位摘要、证据摘要值与处理事件，采用独立短租约、原子替换和 8 MiB 上限。保存后自动[备份](#开发分支上的数据备份)。本机记录缺失时执行 `scripts\build.bat review restore` 从干净备份恢复，已有记录不覆盖。

### 版本更新记录

`notes list` 的 `missingTranslations` 列出缺译条目、修订和字段。编辑回执 `clearedTranslations` 列出需重填的英文。双语稿缺译时仍拒绝导出。要补录旧范围已核实的受影响基线，先核对该范围选中的条目修订与行为提交，再运行 `notes baseline SLUG --rev 最新修订 --source-rev 旧范围修订 --affected-base 基线提交 --reason 核对依据`。仅同一修复行为、指定旧修订和确切基线适用。旧稿保留原文、原提交和原验收状态。

主仓库的 `commit`（含语言资源提交）及 `acceptance-commit` 保存任务、批次和修订关联。成功释放事务后由 `notes` 索引提交。完成或事后登记的人工验收按任务、批次和编辑修订提供参考，同一候选的验收不自动证明所有条目通过。写入失败时照提示重试索引，不重复提交。使用看板相同的 Python 3.8+ 和标准库。

以下示例中的任务、提交、条目名和修订号按现场替换。文案、验收与基线规则见[更新日志](../.agents/rules/delivery.md#面向用户的更新日志)。

```bat
scripts\build.bat notes sync
scripts\build.bat notes list --pending
scripts\build.bat notes list --task task-A
scripts\build.bat notes edit lock-widget --rev 0 --kind feature --commits abc1234,def5678 --title "右键选择「锁定组件」就能固定它的位置。" --detail "锁定后仍可点击组件里的按钮。" --rank 10
scripts\build.bat notes edit page-api --rev 0 --kind feature --section widget-api --commits abc1234 --title "组件开发者可以订阅桌面页面变化，制作自己的页指示器。" --en-title "Widget developers can subscribe to desktop page changes to build custom page indicators."
scripts\build.bat notes edit lock-widget --rev 1 --commits 123abcd --evidence checked --proof "候选交互记录中的锁定和点击场景" --reason "补充验证，保留原文"
scripts\build.bat notes edit docs-internal --rev 0 --state ignore --task task-B --reason "只改内部文档"
scripts\build.bat notes merge lock-tip --rev 1 --into lock-widget --into-rev 2 --reason "提示属于同一操作"
scripts\build.bat notes edit lock-widget --rev 3 --state withdraw --commits 4321abc --reason "本次版本撤回该行为"
```

- `sync` 索引开发历史，默认从首次登记时最近一次修改 `version.json` 的提交之父开始。手工提交后补跑，发现历史分叉先核对再用 `sync --base REF` 重定开发基线。自动索引失败按提示携带 `--receipt ID` 或 `--acceptance ID` 重试。缺失的旧关联不得根据提交标题猜测。
- `edit` 条目名用简短小写英文、数字、点、下划线或短横线。新建用 `--rev 0`，修改传该条目当前 `rev` 和 `--reason`。旧修订冲突须重读。来源使用至少七位的唯一提交前缀，后续修订累加来源。只传 `--task` 会关联该任务在本版本中的所有协作提交，多个结果应明确传 `--commits`。两者同传可为手工提交补充任务归属。改变或撤回行为须带上对应的新提交，以便还原早期构建。
- `--kind feature|improvement|fix` 对应新功能、优化和 Bug 修复。`--rank` 为 0–999，同一公告分组中数值小的优先，默认 50。`--state include|hold|ignore|withdraw` 控制去留。合并将来源转给保留条目，保留双方历史，重核最终描述。`--channels steam,github` 默认两个渠道，可限定一个。
- 按[公告分组](../.agents/rules/delivery.md#公告分组)给组件开发者条目加 `--section widget-api`。新条目默认按类型分组，修订时省略该参数沿用原分组，显式传 `--section auto` 恢复按类型分组。`list` 的 `section` 显示实际分组，`kind` 保留变化类型。组件 API 修复仍用 `--kind fix` 并核对基线与证据。
- `--evidence pending|checked|user|failed` 独立于去留。后三者须有 `--proof` 简述实际依据，禁止写敏感内容。新增来源或合并后重新判断。存在未复核失败时预览排除该项，核实影响后可补证。公开标题和详情只填单行正文，首句由工具加粗。中文改写后用 `--en-title` 和 `--en-detail` 补齐英文。
- 修复用 `--commits 修复提交 --introduced 引入提交` 分别记录。已核实具体基线受影响但无法确认引入点时，用 `--affected-base 基线源码 --reason "核实依据"`，可在后续修订中补充其他基线。起点不含该问题、同段引入又修复或证据待核对时，渠道稿件略过该修复并显示原因。开发记录仍保留。后续只补验收的提交加 `--evidence-only`，避免把上段已有的能力当作本段新增。

```bat
scripts\build.bat notes range steam --base PREVIOUS_PUBLIC_SHA --target BUILD_SOURCE_SHA --label "Build 12345678"
scripts\build.bat notes range github --base PREVIOUS_RELEASE_TAG --target DEVELOPMENT_SHA --label "v1.0.22.0"
scripts\build.bat notes list --channel steam --full
scripts\build.bat notes export --channel steam --format steam
scripts\build.bat notes export --channel github --format github
```

渠道范围由维护者核实后指定，引用解析为确定的 SHA，目标选开发历史中的源码提交。旧版本分支已压缩时，仅当完整 Git 树一致才将其映射到当前开发基线，保留原标识。无法证明时手工核对，不猜测实际生效版本。重新指定范围替换该渠道预览。 `list --full` 按 Git 拓扑给出提交、来源、条目修订、依据与草稿。只读查询可加 `--version A.B.C.0`。默认导出中文审阅稿，Steam 为中文 BBCode 正文，GitHub 为中英 Markdown，译文不完整时拒绝双语导出。

导出只写标准输出，不上传。发布按原流程另行授权。回查实际生效后可用 `notes shipped steam --rev N --proof "实际回查依据"` 或同格式的 `github` 登记渠道、端点、条目修订及依据，`N` 取审阅时的全版 `revision`。该记录不能代替 Steam 生效提交或实际 Release。

每版数据在 `.build/collaboration/release-notes/<版本>.json`，含版本历史和来源，独立于任务归档。写入使用专用短租约和原子替换，单版上限 8 MiB。通过命令维护，换机或迁移前执行下节的收尾命令。

#### 开发分支上的数据备份

主仓库的 `collaboration-backups/` 只收三类公开数据。录入前去除私有讨论、凭据、个人路径和未获准公开的原文。脚本检查常见敏感标记。普通任务、消息、运行日志和锁文件不备份。

| 数据 | 提交时机 | 备份路径 |
| --- | --- | --- |
| 协作反馈 | `add/update/close/reopen/repeat` 成功保存后逐次提交 | `feedback/ledger.json` |
| 静态审查 | 导入或决定有实际写入时自动提交 | `review/ledger.json` |
| 更新日志 | 首次 `notes sync` 建立备份，之后每版从上份备份起累计新增 5 笔开发提交时保存。手工提交在下次索引时计入，跨过多个间隔只备份最新状态 | `release-notes/<版本>.json` |

备份在当前 `release/vA.B.C.D` 分支持有协调器的 `git.lock`，只提交指定文件，随正常代码推送。备份提交可改变 HEAD。引用业务提交时用原提交回执的 `commit`。纯备份提交保留在历史图中供核对发布端点，跳过更新日志计数、待整理列表和再次触发。备份目录不参与构建输入和候选捕获。

```bat
rem 分支开发结束时索引最后一批提交并备份，未满 5 笔或只改了文案也执行
scripts\build.bat notes sync --quiet --backup
rem 单独补存当前或指定版本的原有记录，以及反馈和静态审查
scripts\build.bat notes backup
scripts\build.bat notes backup --version 1.0.22.0
scripts\build.bat feedback backup
scripts\build.bat review backup
```

核对回执中的 `committed` 或 `unchanged`、路径和提交号。常规备份失败时原登记已保存，按提示只补备份，避免重复写入事件。目标有其他改动、历史分叉或检测到敏感内容时先保留现场并核对原因。收尾命令失败返回非零，修正后重试。标准 squash 在切换分支前执行同一命令。

新检出缺少本机数据时，命令会读取对应的干净 Git 备份，更新日志在 `notes sync` 时、反馈和静态审查在下次变更时写回本机。已有本机文件优先，损坏时保留原件并核对对应版本的 Git 历史。恢复后用 `review list --status all`、`feedback list` 或 `notes list --full` 核对修订和内容。上次备份以来尚未提交的人工修改只能从原工作区找回。

#### Steam 分段与 CSV 前回查

按[公告规则](../.agents/rules/delivery.md#按提交整理-steam-更新日志)执行。以下命令由负责整理的 Agent 使用，`BUILD_ID` 等替换成实际值。

```bat
scripts\build.bat notes sync --public --build BUILD_ID
scripts\build.bat notes list --channel steam --segment since-public --full
scripts\build.bat notes list --channel steam --segment test-BUILD_ID --full
scripts\build.bat notes list --channel steam --segment public-BUILD_ID --full
scripts\build.bat notes export --channel steam --segment review-BUILD_ID --format steam
```

- `sync --public` 通过 SteamCMD 匿名刷新 App 信息，原始回查留在本版 `steampipe/receipts/public-<Build>/`。可指定 `--steamcmd 路径`，客户端处理遵循[恢复规则](../.agents/rules/delivery.md#steamcmd-客户端恢复)。普通看板刷新和日常提交只读本地记录，不登录 Steam。暂不确定目标时先省略 `--build` 查看最新记录，再核实发行目标。
- 核对 `steam.latest`、`lastTest`、`history` 和 `warnings`。历史中的 `recorded` 表示查到独立 public 生效提交。带 `--build` 时按返回的 `steam.review` 取稿。拟发布目标用 `review-编号` 对当前正式版，目标已转正用 `public-编号` 对上次正式版。回查失败或未返回有效区间时，先对照 Steamworks 历史补齐证据。离线期间多次转正、回退、同一 Build 重复生效不能只靠当前快照恢复。
- `since-public` 从最近一次核实的 Steam 正式版源码之后预览到当前分支最新已登记提交。此范围随登记更新，可供审阅和导出，不能用于归档已发布的公告。跨版本首次使用时可用 `notes sync` 核对源码衔接。
- `test-编号` 比较两次相邻测试源码，`candidate-编号` 比较测试发布时的正式版与本次测试。起点不含，终点包含。跨版本时核对压缩前后完整 Git 树，保留上版 Steam 目标之后尚未进入 Steam 的提交。记录中的源码以打包时内容为准。每次整理需再核对最终差异、实际载荷和事实依据。
- SteamPipe 成功上传后自动索引本次回执，按 SetLive、Build、Depot 清单、打包快照和 Git 文件内容匹配发行源码。预览不登记。失败只重试 `notes sync --upload 上传日志文件名` 或补齐发行记录再同步，勿重复上传。实际生效仍按[发布登记](../.agents/rules/delivery.md#每次-steam-生效的-git-记录)保存，完成后运行 `notes sync`。已核对的正式公告可用 `notes shipped steam --segment public-编号 --rev N --proof "依据"` 另行归档。
- 旧版用 `notes sync --version A.B.C.0` 从本地同名版本分支、发布记录与历史回查重建，无需切换检出。整理、查询或归档旧版也加 `--version`。不会根据提交标题编造玩家文案。

### 独立子仓库提交

当前 `commit` 和 `task-list.sourceChanges` 的 Git 根固定为主仓库；后者不枚举被忽略的独立子仓库，`pending: []` 不能证明这些仓库已提交。每个实际 Git 根均须单独核对分支、远程、差异、未跟踪文件与暂存区。

`independent` 任务在实际 Git 根使用明确路径的 `git commit --only -F <UTF-8消息文件> -- <本任务路径...>`，保留其他暂存项；新文件先仅对本任务路径 `git add --intent-to-add`。这也适用于主仓库中的独立社区组件。检查实际提交文件、HEAD 及剩余差异，将路径、验证和提交哈希写入 Task 进展后关闭。不调用宿主 `claim/commit`，不为本地提交加入宿主批次；同文件存在他人改动时先协调归属。

混合任务确实同时参与宿主批次和子仓库修改时，才继续以主仓库相对路径 `claim` 子仓库范围。其本地提交复用 `build_ownership.ps1` 中的 `Invoke-OwnedCommit`：持有主协调器 `.build/collaboration/git.lock` 排他租约，核对当前任务、批次、修订与路径归属，将已认领的子仓库前缀映射为仓库内相对路径，再在实际 Git 根调用该函数并提供 UTF-8 消息文件。该调用使用 `git commit --only` 保留其他暂存项，回执另存任务目录；冻结后的内容须先通过原 `Assert-CommitIdentity`，不改写协调器的仓库根或既有状态。租约占用、归属变化和输入变化时等待或重开，不删除锁、不接管其他任务。

子仓库提交后核对实际提交文件、HEAD 和剩余差异；收尾逐仓审计，不以主仓库的关闭回执替代子仓库结果。本地保存及远端动作的授权边界见[提交规范](../.agents/rules/delivery.md#提交规范)。

### 本地等待、有限重试与失败续修

完成自身编辑后默认 `ready-and-wait`，前台按声明计划中的 `lightChecks: ["builtin-basic"]` 执行一次只读检查并等待屏障。
相同修订的活跃工作进程复用；没有变化时不重复检查、构建或调用模型。只读走查发现需修改时仍先 `begin` 原子重开。

需要等冻结批次结束、文件归属释放或其他编辑者关闭时，可登记一个持久化观察票据（安装好的 Python 3.8+）：

```bat
scripts\build.bat watch start task-A --condition window --timeout 1800
scripts\build.bat watch start task-A --condition files --files src/example.cpp --timeout 1800
scripts\build.bat watch start task-A --condition peers --batch BATCH --revision REVISION --timeout 1800
scripts\build.bat watch start task-A --condition result --batch BATCH --revision REVISION --timeout 1800
scripts\build.bat watch status --ticket TICKET
scripts\build.bat watch resume --ticket TICKET --timeout 1800 --reason "已诊断退出的只读等待进程"
scripts\build.bat watch cancel --ticket TICKET
```

`window/files` 可在新任务 `begin` 前调用；`peers/result` 必须使用已有登记的批次和修订。
票据观察每 2 秒在本地进行，不执行模型/API、检查、构建或编辑授权。默认 `--timeout 0` 不设截止时间，等到条件满足、需要处理的故障或显式取消；有界等待可设为 1～86400 秒。无截止时间的票据记录 `deadlineUtc: null`，旧有截止时间仍有效。
`start` 的相同条件复用票据；仅在旧票据终止后显式 `--new` 才创建新票据。超时/退出不清活动登记。
结果先写不可变 `.build/collaboration/<ticket>.wait-attempt<N>.json`，再更新 `.wait.json`；进程身份和内核租约防止重复工作进程。
明确退出的等待进程需显式 `resume`；陈旧编辑者和检查永远不自动完成。未知占用、检查失败、构建退出或自身登记阻止归属释放时返回 `attention`。

票据 `eligible` 只表明曾观察到可操作窗口，恢复时必须重新 `begin/claim` 取得实际权限。
就绪任务的文件归属会保留到批次结束；不要让自己的 `editing` 登记一边阻止本批结束，一边等待其他就绪者释放文件。
同目录同文件仍需明确协调编辑顺序；未声明归属的活动任务无法自动证明文件可用。
传统 `begin/finish/wait -WaitSeconds N` 仍可作为一次长阻塞工具调用，进程内轮询不等于模型轮询。

默认保持对话活动，执行阻塞 `ready-and-wait/watch wait`；脚本等待不重复向模型返回。工具因时限 yield 时继续同一 session，不重新启动 status 命令。后台结束回合仅是明确选择无人值守时的选项。
后续回合只读一次票据及结果再恢复操作；不要用“status → 短睡眠 → status”消耗模型调用。
本地完成、看板变化和持久结果不会自动唤醒 Work 对话；当前没有可信的本地事件回调入口。
Work 的回合结束通知只能提醒当前回合结束，不代表后续构建完成或任务已全部完成。

计划执行由 `build_batch_tests.ps1` 调用 `build_test_retry.py`：生产构建和首次测试运行只执行一次。
工具测试移除后，当前自动重试白名单为空；保留旧记录读取和有界重试实现。历史准入要求为 CTest `retry-isolated-resource` 标签、自建资源已释放及绑定本次运行 token 的结构化 `isolated-port-race/exitCode 75` 信号。
普通断言、编译错误、任意 timeout、77 跳过、缺报告、用户进程占用均不自动重试。
不会按日志关键词猜故障类别，也不关闭用户进程或叠加 CTest 的无限/全套重复。

每项最多 3 次（首次 + 2 次），退避 1/3 秒，总重试预算 300 秒。仅重跑合格失败项，保留原计划集合和分母。
源码/相关环境、测试二进制和工具指纹改变会中止，不能混用不同输入的通过记录。
首次报告、每次单项 JUnit/日志/不可变尝试记录以及汇总 `<batch>.retry.json` 都保留。
重试通过标 `passed-after-retry / flaky`；耗尽、未执行、环境阻断和输入失效分别显示，首次失败不会被抹掉。
中途崩溃后旧执行 ID 禁止自动重放（即使已完成尝试的汇总尚未落盘）；保留记录、诊断并进入新的续修尝试。
仅已审查的用例可以扩展白名单与结构化信号；标签或退出码自身不能授权任意测试重试。

完整计划还必须完成输出隔离检查点。coverage 的可选 `postChecks.outputIsolation` 记录
`not-run/passed/failed`、开始/完成时间、实际退出码和错误；初次 configure 前即写 `not-run`。
首次 CTest 失败时未执行的检查点，在合格失败项补测通过后单独执行一次，不重新配置、编译、
整理输出或运行 CTest。已失败的检查点不会自动重跑，也不会被测试重试通过覆盖；旧完整 coverage
缺少此字段时按未执行处理。检查点前后仍核对源码、工具和测试产物指纹，失效时不能声称全量通过。
任务的可选 `requiresOutputIsolation` 区分完整请求和同批的定向请求；现有字段和 CLI 保持兼容。

依赖宿主运行目录的 CTest 条目以 `host-runtime` 标签声明；定向入口从实际选择清单推导占用预检
和构建后整理，不维护另一份目标名列表。旧清单仍可通过 command/REQUIRED_FILES 中的宿主绝对路径识别。
显式 Shell 重载由持有外层执行租约的 owner 在创建私有构建 Job 前处理，等待方不执行进程操作。
恢复的 Explorer 不继承私有执行凭据；构建子进程仍受原子的 Job 分配和取消/崩溃时 kill-on-close 约束。
预检失败的关联日志和独立 `.preflight.json` 保留原始错误及退出码，成功后的凭据恢复不依赖 Job 日志前缀。

失败结束一次执行尝试，不删除已保存成员、需求、冻结计划、输入、日志和责任交接：

```bat
scripts\build.bat status -Batch FAILED_BATCH
scripts\build.bat repair task-A -Batch FAILED_BATCH -Revision FAILED_REVISION -Reason "依据编译诊断续修"
rem 保存返回的新 batchId/editRevision，再 claim 文件、修改和 ready。
scripts\build.bat claim task-A -Batch CHILD_BATCH -Revision CHILD_REVISION -Files src/example.cpp
scripts\build.bat ready task-A -Batch CHILD_BATCH -Revision CHILD_REVISION
scripts\build.bat repair-abandon -Batch FAILED_BATCH -Reason "本次续修明确放弃；保留失败证据"
```

续修复用尚未冻结的 `editing` 批次；没有该批次时才创建新的执行批次 ID。不同失败来源的 `repair` 可以合入同一批次，也可以加入普通开发批次，共同编辑后只冻结、构建一次。即使某个成员已先就绪并设置成员封口，只要候选尚未冻结，关联续修仍可加入；普通 `begin` 的封口规则不变。已冻结、执行或排队的候选不能追加成员。

例如两个任务各自有失败结果时，先分别续修登记，再分别修改和就绪，无需先等待另一任务单独构建：

```bat
scripts\build.bat repair task-A -Batch FAILED_A -Revision REVISION_A -Reason "修复任务 A 的实际失败"
scripts\build.bat repair task-B -Batch FAILED_B -Revision REVISION_B -Reason "修复任务 B 的实际失败"
rem 两次回执复用同一尚未冻结的 batchId；各自保存自己的 editRevision。
rem 各自 claim 实际文件、完成修改并重报 plan，再 ready-and-wait。
```

第二个任务必须在候选冻结前加入；已冻结候选的输入、成员和结果身份保持不可变。

`repairSources` 逐项记录直接父批次、各自 `logicalBatchId/attempt` 和原因；每个父批次的 `.repair.json` 映射都指向同一子尝试。批次上的旧 `repairOf/logicalBatchId/attempt` 字段是第一个来源的兼容视图，单次 `repair` 回执中的逻辑轮次和次数对应本次传入的父批次。旧单来源记录仍能读取，不修改既存失败证据。较旧的活动协议不能导入较新的失败协议，也不会被自动升级。

重叠成员只保留一个当前登记，已有修订、文件归属和自己的计划不被覆盖；其他来源的需求作为附加验证义务合并，原检查被替换后重新执行。正在处理另一个来源的请求者不能借 repair 重开自己已有登记，应使用当前批次/修订。实际文件冲突继续由 claim 拒绝，不再因父批次不同人为串行等待。
原需求保留在 `originalRequirement`，其他成员无需重登原需求；每个成员保留 scope/suites/tests/inputs/reason（包括 none 和显式 manual），合并去重。repairOf 和未知/公共/基础设施 scope 均不强制 full；仅保留符合明确触发条件的显式 full 需求，历史 scope 推导的 requiredFull 标记不再升级选择范围。修复者按新输入重报实际依赖与失败/受影响测试，不能凭关联身份伪称旧覆盖通过。旧修订、检查和测试通过不沿用：
继承成员重新只读检查；后台不可用时前台完成全部 pending 成员的检查，修复者必须重新取得文件归属（旧归属不自动授权），冻结后统一重测当前输入。
重复 `repair` 不重开已就绪编辑者；进一步修复必须引用最新失败子尝试，不能覆盖祖先结果。
映射落盘中断时从活动批次的 `repairSources`（旧记录回退 `repairOf`）对账，包含非首个来源和已冻结候选；未知遗失或冲突映射拒绝创建重复尝试。合批追加成员与需求，不替换或清空已有活动登记；只有冻结、协议或真实登记/文件冲突才等待对应窗口。
`repair-abandon` 只关闭没有活动续修登记的关联，不代替别人撤销活动登记；活动任务只可显式退出自己停止的编辑登记。
旧活动协议不强制迁移。失败归属仍通过 `issue` 保存证据，受影响覆盖不等于已确认缺陷责任。


### 默认阻塞等待与共享语言条目

同键多语言修改用 `resource prepare ID --batch B --revision R --all-languages --keys KEY,KEY2`，按回执 `patches` 分别填写译文或用 JSON null 删除。将 `requestIds` 原样传给 `resource apply ID --batch B --revision R --request IDS`，再用 `commit ... -ResourceRequests IDS` 保存。批量申请仍是一种语言一份请求；在同一事务内先检查所有旧值及归属，再逐个原子写入。遇到 I/O 中断保留各自回执，核查现场后用相同参数续接。

```bat
scripts\build.bat ready-and-wait task-A -Batch BATCH -Revision REVISION
scripts\build.bat watch wait task-A --condition window
scripts\build.bat watch wait task-A --condition files --files src/example.cpp
scripts\build.bat watch wait --ticket TICKET
```

默认保持对话活动，执行阻塞 `ready-and-wait/finish/wait/watch wait`，不设截止时间；`-WaitSeconds 0`（watch 为 `--timeout 0`）可显式表达同一语义，正数指定有界等待。脚本持续等待结果或需处理事件，无变化时不重复向模型返回；本地观察不产生模型请求。工具因传输时限 yield 时继续同一 session，不重新启动 status 命令或提交候选。取消观察不取消共享 Run。后台结束回合仅是明确选择无人值守时的选项；测试内部的故障兜底时限不随观察接口改变。

完成者的文件声明保留为来源追溯；新任务可在活动编辑窗口 claim 接手，仍在编辑的代码文件需排队。接手只读检查在全体编辑结束后自动重验，原测试要求保留，不需要原会话修改文件。原会话旧轮次或 finished 状态不能再次写入。
文件观察继续等待前序认领路径的未提交差异，遇到无归属的脏路径时提示审阅。已就绪成员仍可走现有显式交接；`eligible` 只表示当时可尝试，实际 `claim` 重新核对编辑归属和 Git 状态。
没有编辑批次时，文件或窗口观察还等待独立执行持有的 `build.lock`。旧批次观察遇到同成员的新批次时仍返回原结果，附 `newerBatchId` 和 `verificationForCurrentEdits=false`。旧结果若是通过，观察进程返回 5，原件和测试判定保留。

明确豁免清单为 `scripts/shared_resources.json` 中列出的 `lang/*.json`；语言条目使用以下安全路径，无需原对话同意：

```bat
scripts\build.bat resource prepare task-A --batch BATCH --revision REVISION --file lang/zh-CN.json --keys font.title,font.family
rem 编辑返回的 patchFile，仅填写已准备的键。字符串用于新增或更新，null 用于删除。
scripts\build.bat resource apply task-A --batch BATCH --revision REVISION --request REQUEST_ID
scripts\build.bat resource status --request REQUEST_ID
scripts\build.bat commit task-A -Batch BATCH -Revision REVISION -ResourceRequests REQUEST_ID,OTHER_REQUEST_ID -MessageFile C:\Temp\task-a-locales.txt
```

prepare 默认有效十五分钟（`--timeout` 至多一小时）。apply 持有短时 state/Git 事务锁，重读最新文件，仅比较已声明键的旧值；不同键合并保留，相同键旧值改变拒绝，忙时重复同一 apply 请求排队。新增或更新使用字符串，删除使用补丁中的 `null`，资源文件继续保存纯字符串键值。保留其他键顺序、无关内容、BOM 和换行。每个受支持语言仍需真实翻译。成功请求可重复读取同一结果；中途崩溃留写入意图，不重放不确定写入。token 过期、旧轮次、finished 编辑者和冻结批次均拒绝。准备/写入不授予任意代码文件豁免，也不撤销活跃代码声明。

`-ResourceRequests` 与 `-Files` 分开调用，使用当前登记或冻结检查点提交所列回执仍归本任务的语言键。
提交核对 HEAD、工作区和暂存区中的选定键，保留同文件的其他键和其他已暂存路径。选定键冲突时先处理冲突。
同文件的暂存版本与 HEAD 一致，且工作区键值差异完全对应已登记的资源修改、既有键相对顺序一致时，新键按工作区中的相对位置提交。这样并行任务按不同顺序提交时，新增键仍可和工作区对齐。其他情况沿用原有的追加方式。键级提交保留工作区文件原样。
此入口沿用 Git 的 `commit.gpgSign` 设置。存在活动提交钩子时会拒绝按键提交，以免跳过仓库的提交检查。
任务重开后，仍待提交的键随任务保留。关闭任务前先提交这些键，取消任务也需要先处理待提交键。
旧版回执缺少键归属凭据时，按整文件流程审查并明确认领。
如提示已有语言提交待恢复，保留原回执和锁，重试原提交命令。协调器核对原 HEAD、索引和请求身份后恢复。

共享文件禁止从陈旧副本整文件写回；所有协作写入须走上述事务。整文件重排、格式转换或结构调整用 `claim -Files lang` 串行编辑，并先等待其他活动语言编辑结束。脚本不能拦截绕过规则的普通编辑器，未经协作接口的同时保存仍须人工解决。

### 缺少依赖与退出码

### 调查登记与协作事件

调查与编辑权使用两个独立修订；调查不会加入构建屏障，也不会由超时自动结束。

### 宿主参与与独立任务

Task 的 `hostParticipation` 接受 `host/independent`；旧记录及未传参数的调用按 `host` 兼容，自动心跳保持已有选择。选择依据只在[根规则](../AGENTS.md#任务与协作)维护。CLI 示例：

```bat
scripts\build.bat task-open website-copy -TaskName "更新官网功能说明" -HostParticipation independent
scripts\build.bat task-stage website-copy -TaskRevision 0 -TaskPhase editing -Progress "范围 SnowDesktop_Website/src；独立更新官网文案"
rem 独立检查、明确路径的本地提交，再记录实际验证与提交哈希
scripts\build.bat task-close website-copy -TaskRevision 1 -TaskPhase completed -Progress "实际修改路径、检查结果及本地提交哈希"
```

独立任务不创建宿主编辑成员，不申请宿主构建执行租约，不需要 plan/ready 或等待宿主批次；即使误调用 `begin`，也只返回独立任务说明，不生成 batchId/editRevision。看板及紧凑 status 显示其宿主参与范围，任务进展记录实际改动路径、验证及提交引用。

DSH 使用 `snow_collaboration {"action":"open","text":"更新官网功能说明","hostParticipation":"independent"}`；后续只需 progress/close。标准 write/edit 对独立社区组件、独立网站/商店/宣传目录及不参与构建的根文档进行路径核对，拒绝链接逃逸、Git 元数据、宿主源码及共享设施；与宿主已认领路径重叠时仍拒绝。自定义工具及 shell 沿用规则中的范围与数据保护要求。该核对不提供独立任务间的文件锁或子仓库 Git 审计，独立提交仍须逐仓检查。

修改范围时，CLI 用 `task-stage ID -TaskRevision N -HostParticipation host|independent`；DSH 再次 open 时传入选择。只修改选择会增加 Task 修订并保留已有进展、阶段和进展时间。只要任务仍属于活动宿主批次或候选，就拒绝切换，避免借元数据更改移除验证义务。旧任务只在等待 begin、尚未加入批次时，先停止其原等待进程再切换；已加入的自身编辑登记，确认自身操作停止后按既有 `recover ID -Batch B -ConfirmStopped -Reason ...` 撤回，再切换同一 Task。已经就绪/冻结且不能撤回时等待其原结果归档。保留源码、原批次、验证记录和其他任务，不手改协调状态。

以下是参与宿主的调查和编辑示例：

```bat
scripts\build.bat task-open task-unique -TaskName "调查构建等待" -Adapter dsh -HostParticipation host
scripts\build.bat task-stage task-unique -TaskRevision 0 -TaskName "定位编译槽等待原因"
scripts\build.bat task-stage task-unique -TaskRevision 1 -TaskPhase investigating -Progress "已找到等待入口" -RequirementsRevision 1
scripts\build.bat task-list
scripts\build.bat begin task-unique
scripts\build.bat claim task-unique -Batch BATCH -Revision EDIT_REVISION -Files scripts/example.ps1
scripts\build.bat edit-verify task-unique -Batch BATCH -Revision EDIT_REVISION -Files scripts/example.ps1
```

`task-open` 对未关闭 ID 幂等；重复调用只刷新 `lastHeartbeatUtc`，保留 progress、lastProgressUtc、任务/需求修订、阶段、名称及编辑许可，不复活已关闭 ID。每个任务用独立 ID。`task-stage` 支持 investigating/editing/waiting/awaiting_input/blocked/validating，进展为任务自身报告，不能作为编辑授权或验证证据。汇报时机遵循[任务与协作](../AGENTS.md#任务与协作)的事件条件；存活心跳不代替有意义进展。Task 与事件保存在现有 state.json 的 taskLedger 中，沿用短时原子事务，不维护另一套调度状态。`begin` 对旧调用补录，来源为 begin-compatibility，不伪造调查起点。批次结束后显式 `task-close ID -TaskRevision N -TaskPhase completed/cancelled`；关闭不能清除活动编辑登记。

更新既有任务名使用 `task-stage ID -TaskRevision N -TaskName "具体任务目标"`。名称为 1–160 个字符的单行文本；只传名称时，保留原阶段、进展、进展时间、阻塞、需求修订和编辑权，只增加 Task 修订并刷新心跳。与 `TaskPhase/Progress/Blocker/RequirementsRevision` 同传时也按原规则更新对应任务状态。自动 task-open 不改名；名称与任务 ID 的职责及汇报时机见[任务与协作](../AGENTS.md#任务与协作)。

适配器可在 `task-open` 显式传入 `-Capabilities beforeWriteGate,boundedWait,liveProgress,activeTurnSteering,idleWake`，只声明已实现且配置可用的名称；`none` 撤回声明。声明须与登记的 `-Adapter` 一致，未知名称拒绝。省略参数保留既有声明；更新声明不改变业务修订、业务进展时间或编辑许可。这是适配器最近声明的功能范围，不是在线探测、实机验收或授权，仍结合心跳时间与实际证据判断。

`task-stage` 回执附带本任务尚未由 Agent 确认的急件索引：`urgentEvents` 最多 8 条，只含序号、发送者、种类等元数据；`pendingUrgentCount` 是未读总数，`urgentEventsTruncated` 表示仍有未展示项。普通消息和其他任务的定向急件不触发提示。发现急件后用现有 `event-read`（DSH 为 `messages`）读取正文，再显式 `event-ack -AckLevel agent`；返回提示、读取正文和 adapter 确认均不会代替 Agent 确认，也不改变编辑许可。

```bat
scripts\build.bat event-post task-unique -Target target-task -EventKey requirement-unique -EventKind requirements -Importance urgent -Text "需求已更新，请复核" -RequirementsRevision 2
scripts\build.bat event-read target-task -AfterSequence 0
scripts\build.bat event-wait target-task -AfterSequence 0
scripts\build.bat event-ack target-task -Sequence 1 -AckLevel adapter
scripts\build.bat event-ack target-task -Sequence 1 -AckLevel agent
```

消息以 EventKey 幂等，重用键但改内容会拒绝。普通 `Target=*` 广播固定投递给当时已登记且未关闭的任务；紧急广播只投递给指定活动批次中未关闭、未撤回的参与者，并持久记录 `batchId`。可显式传 `-Batch`，省略时只允许从发送者唯一的活动批次推断；没有关联或关联不唯一时拒绝，不回退到全项目。批次可以是当前编辑窗口或仍在执行的捕获候选，二者不混发；后来加入者不追收旧广播。显式 `-Target task-id` 保留定向语义，调查任务无需为接收定向消息申请编辑权。DSH 仅自动投递仍关联活动批次的紧急广播；历史广播和缺少批次信息的旧广播保留可读，不再自动唤起。事件写入、适配器收到、智能体确认分别记录。read/wait 不代替确认；单次返回至多 100 条，续读以最后实际返回的事件 sequence 为游标，不用顶层高水位跳过后续页。event-wait 默认不设截止时间，等待游标后的下一事件；显式 `-WaitSeconds N` 可设有界等待，超时返回空事件和 timedOut，不取消任务或构建。finish/wait 在等待阶段收到未确认紧急事件时返回 6，保留编辑登记和批次；执行中的编译不会因观察者退出而在此接口里取消。只在安全等待边界检查事件，持久 Run 的独立执行在后续批次实现。

任务登记和候选捕获按原子事务写入协调状态。普通协调事务、Run 和资源补丁统一以紧凑 UTF-8 JSON 写入 `state.json`。现有文件达到 4 MiB 后，登记、续办或关闭任务时会批量归档至少 64 条符合条件的已关闭任务。达到 6 MiB 后，本轮会归档所有符合条件的旧任务，包含不足 64 条的批次。最近登记的 200 条、活跃批次中的任务、正在验收的任务，以及仍记录待处理源码差异的任务保留完整记录。协调器先持久化 `.build/collaboration/task-archives/` 下按内容寻址的历史文件，再原子发布任务索引。归档失败时保留完整在线记录并继续任务事务，网页看板显示写入失败或达到 6 MiB 时无可归档旧任务的原因。备份协调器时将归档目录和 `state.json` 一同保留。

任务索引保留 ID、名称、关闭状态、修订和续办关系。`task-list`、`status` 及 DSH 协作插件 0.2.29 起按需读取完整历史。事件、读取游标、确认回执、验收和源码所有权继续保存在在线账本。事件账本达到 4096 条后拒绝新增，保留全部未消费消息，需通过审阅后的迁移归档。当前 CLI 能力声明不含 DSH 写入拦截或 idleWake；DSH 插件会通过宿主能力接入，悬浮窗读取同一接口，网页保持只读。普通编辑器和任意 shell 写入不能被单独的 edit-verify 校验强制拦截。

同一会话开始下一项工作时用 `task-new CLOSED_ID -TaskName "下一项具体目标"`。协调器返回新 `task.id`，保存 `previousTask/continuationRoot/generation`；旧任务保留关闭状态、证据和消息，新的任务重新 begin/claim，适配器不接收旧许可。活动任务改目标继续 task-stage 改名；自动心跳不创建下一任务。对旧的前序 ID 再次 task-new 会拒绝并提示查当前任务。

已结束自身编辑、检查通过且路径已提交/交接时，可显式 `task-close ID -TaskRevision N -TaskPhase completed -DeferBatchResult -Progress "最终摘要"`，在共同候选尚未结束时关闭 Task。回执任务中的 `deferredBatchIds` 保留待归档批次；共同批次、参与者来源、Run 和结果照常保留。Run 提交前须保留至少一名活动参与者，构建预留尚未写出 Run 身份时稍后关闭；已关闭成员的等待者只观察，不竞争构建执行权。仍在编辑、检查未通过或人工验收区间未结束时拒绝，不撤回成员或取消其他执行。Task 完成与候选最终验证结果分开报告。

`status ID -Compact` 是同一通用只读接口的有界投影：当前任务、批次与自身成员摘要，最多 32 名成员/路径、8 个活动候选和 8 条最近消息摘要，附总数及截断标记；历史批次可加 `-Batch B`。去掉 `-Compact` 保留完整状态。消息正文通过 event-read 读取后显式确认，摘要不代替急件处理。

### 运行时依赖

持久 Run 仅将 Windows 共享/锁冲突（32/33，包括 PowerShell 包装的异常）识别为短暂占用。
批次请求预留状态事务最多等待 30 秒；执行器入场时保留队列与取消能力。其他 I/O 或权限错误直接报错，
不会因异常包装误判为排队，也不会因一次短暂状态读取而使整批失败。

基础 plan/claim/ready-and-wait/status/repair 只需 PowerShell，不需要安装 Python。
所有批处理入口、CMake 和构建子进程优先使用 PowerShell 7，未安装时回退系统 Windows PowerShell 5.1。
`SNOWDESKTOP_ENTRY_POWERSHELL` 保存该次执行所选的绝对路径，子进程沿用它；可显式设为系统 5.1 路径做兼容检查。
进程启动前传入 `PSExecutionPolicyPreference=Bypass`，替代重复的 `-ExecutionPolicy Bypass` 启动参数，
保持原有进程级策略，不修改用户或计算机的持久化策略，也不改变组策略优先级。
协调器与看板共用一个 PowerShell 进程；后台等待的启动握手在目标脚本执行前确认就绪。
后台等待只继承自己的输入与日志文件句柄，不继承父命令的输出管道或协作锁句柄；父命令返回后等待进程仍可继续。
六秒内未就绪或启动失败时最多再尝试一次 5.1，保留首次输出、PID、运行时和 JSON 证据；
未发放执行许可的子进程不能运行目标脚本。已开始的目标超时或非零退出不会重放；
Python 入口的总超时包含两次启动和目标执行，不通过扩大原有测试预算掩盖失败。
可选重试增强对 Python 做最多五秒的可执行/版本探测（3.8+）；不存在、别名损坏或版本不足时，
在尚未开始执行前仅回退一次原测试计划。已经开始的执行失败不自动重放，旧失败/尝试与 flaky 标记保留。
票据和语言逐键事务需要 Python；缺少时使用前台 finish/ready-and-wait 和串行整文件 claim，
不能冒充增强功能可用或绕过同键/冻结保护。无自动安装。

现有应用测试由 C++ 原生程序执行，清单由 CMake 的 `SnowDesktopTests` 聚合目标提供；常规应用集合使用 `SnowDesktopAppTests`，核心和快速集合从现有声明标签派生。
工具测试源码、专用夹具、CTest 注册、`SnowDesktopBuildToolTests` 聚合目标及 `tools-tests` 预设已移除。
旧 `scripts/test.bat tools` / `test_manager.ps1 -Mode tools` 在配置或构建前明确报错，不回退为应用测试。
生产构建、协作、看板和发布工具继续使用；工具出现实际问题时再定向排查。
新增验证遵守 [尽量不写测试及临时登记规则](../AGENTS.md#临时验证与长期测试准入)，不新增长期测试或常驻工具回归。

`scripts/test.bat` 的 full、core、fast 和 name/label 使用共同 CTest 预设，并行度统一配置在 `CMakePresets.json` 的 `all-tests.execution.jobs` 中。
full/core/fast 排除 tools、manual 和 temporary；name/label 可显式选择现有按需条目。
各测试使用独立临时目录、日志和端口；共享桌面、Explorer 或宿主运行资源的条目通过 `RESOURCE_LOCK snowdesktop_desktop` 互斥。

`scripts/test.bat list` 优先读取本检出已生成的 Release 清单。在清单不可读时列出 `cmake/testing/Tests.cmake` 中可静态识别的名称并标明来源。实际可用性和标签以配置后的 CTest 清单为准。
编辑中也可查询，无需申请执行租约。回执按 CMake 已记录的配置输入时间戳区分疑似过期、无法判断及未发现更新。
清单缺失（例如只配置过私有候选槽）时，核对 `cmake/testing/Tests.cmake`，或在可取得执行权时用
`scripts/build.bat run start -Task ID -Action tests -Mode list` 显式配置并列出测试。

逐测试运行时文件输入由 `scripts/test_runtime_contracts.json` 显式声明，读取者源码的 SHA-256 必须与审阅记录一致。
文件内容、目录是否存在、直属目录条目和递归目录内容使用不同类型；不存在的可选路径也参与指纹，目录成员新增不会遗漏。
依赖附件保存实际观测，测试执行后比较文件输入端点并将结果关联到原 Evidence；源码审阅过期、未知契约、越界路径或损坏附件均保留原因。
这些记录只覆盖已审阅的文件读取，DLL 加载及外部状态仍未闭合，`reuseAllowed=false`，不会据此省略显式测试。

原工具测试专用的原生模块观察器及其 CMake 接入已移除。历史模块报告及验证凭据的读取逻辑保留；缺少新观察时按原规则报告未闭合，不借旧记录跳过必要验证。

`ready-and-wait` 两种依赖环境下直接返回共同 batch.exitCode：通过/明确豁免 0，失败原码，
用法/状态/检查 attention/等待超时 2，恢复出的取消/中断 4，输入失效 5。
观察 `watch wait` 的 eligible/completed=0 仅表示观察条件满足，其他观察结论=2；result 内仍保留
原始 batch.exitCode，它不是验证入口的通过结论。WaitSeconds 仅限制等待，不取消存活构建；
pipeline 没有新增执行预算。未知存活身份需显式诊断，不抢占或清登记。

新快照将规范化检出路径纳入工具链/配置上下文摘要，保持来源与验证身份；目录分配不再依赖该摘要。
不同检出在唯一工作目录的排他租约下更新冻结源码并重新配置，不再为保留各自缓存而分配多份目录。
旧快照没有checkoutRoot字段时仍按原上下文核对；旧运行包和引用记录保留原身份，旧编译目录只有在核对活动租约、
保存日志及用户数据后才可按明确授权清理。已保存的运行文件独立于编译缓存。

独立工具计划可显式使用 plan -Scope tool -Suites selected -ResourceCpuSlots N -ResourceMemoryMiB M -ResourceShared 复用已有加权准入。需要所有执行成员均声明共享预算；混合独占成员仍独占。实际配置后核对选中测试均有 tools 标签、且无 RESOURCE_LOCK / RESOURCE_GROUPS / RUN_SERIAL，违反时明确失败、保留未运行项。私有 candidate release/debug 在无应用或 Shell 操作时可使用共享加权预算；任意 IDE、默认计划和未声明预算仍保守独占。物理内存余量、Job 硬限制、输入及租约校验不变。此入口要求已审阅测试不访问未声明的桌面或外部资源，不自动把所有工具测试视为独立。

第4版已捕获结果的普通finish/wait核对该Run绑定的实际候选源码和程序：先核对请求nonce、Run/批次/快照及源码身份，再逐个核对程序哈希。原检出目录不是冻结候选的验证根，后续编辑需要新批次；同参与者的新活动批次仍阻止用旧结果验证新编辑。旧协议和没有捕获候选的豁免批次继续核对原工作区；status仍只读查看历史。
