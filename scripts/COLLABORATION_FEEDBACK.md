# 协作系统反馈

协作系统的首要目标是**避免不必要编译，并行任务共享编译成果**。本文件持续收录影响交付效率、等待成本和 token 成本的问题，供后续维护时按证据处理。适用范围包括通用协调器、CLI、构建执行器、看板、DSH 等适配器；DSH 插件负责面板和能力补强，通用任务、执行权与证据语义由协调器维护。

反馈时机和 Agent 义务见 [AGENTS.md](../AGENTS.md#任务与协作)，命令与恢复步骤见[脚本手册](README.md)。原始日志和一次性调查材料保留在忽略的任务目录，本文件只保存定位所需的摘要、稳定标识和证据引用。

## 记录方式

先搜索已有条目；同一问题沿用编号，追加新证据或状态。新问题按 `CF-001` 起递增，记录下列信息即可；尚无数据的字段写“待补”，无需为填表额外运行工具。

| 字段 | 内容 |
| --- | --- |
| 发现时间与来源 | 日期、入口/适配器、Task；有则补批次、编辑修订、Run、插件实际加载版本 |
| 现象与证据 | 触发操作、预期与实际、原始错误或日志位置；明确反馈、源码确认或实际复现 |
| 效率影响 | 是否引发额外配置/编译/测试、阻止成果共享、延长等待、增加调用或 token；量化数据有测量才填写 |
| 优先级与状态 | P0：阻断交付/构建成果使用；P1：严重妨碍任务连续推进；P2：增加操作、读取或理解成本。状态使用待核实、已确认、处理中、待验证、已解决 |
| 下一步与结果 | 最小改进方向、责任边界；实施后补提交、实际验证和剩余限制 |

反馈和维护沿用原任务的 `begin/claim/plan/ready/commit` 流程。文档有路径冲突时，先在原任务的忽略目录保留条目，报告具体阻塞，待可认领时合入。同阶段没有新结论时不重复登记。结果共享仍核对源码、工具、产物、依赖与执行上下文；共享不了时记录具体拒绝原因，未知依赖保持待确认，不据反馈绕过执行权或扩大缓存复用范围。

## 问题索引

首次收录：2026-11-04。CF-001～CF-008 来源为用户转述的 DSH 协作会话反馈；原会话 Task、Run 和完整日志路径未提供。处理任务：`dsh-collaboration-friction-20261104`。下列原始现象按报告保留，源码核对与本轮验证分别记录。

| 编号 | 优先级 | 问题 | 状态 |
| --- | --- | --- | --- |
| [CF-001](#cf-001-持久执行器被父-job-拒绝) | P0 | 持久执行器被父 Job 拒绝，缺少可执行恢复指引 | 已保留提交诊断；原 DSH 启动环境待复测 |
| [CF-002](#cf-002-生成目录被沙箱拒写) | P0 | 沙箱拒写生成目录，被误作 ACL 问题处理 | 已加公共 Git 目录探针；原受限环境待复测 |
| [CF-003](#cf-003-任务关闭后同会话无法继续) | P1 | 同会话无法在关闭后登记下一任务 | 已支持在 task-new 链中补录前序验收 |
| [CF-004](#cf-004-claim-替换语义不明显) | P2 | claim 覆盖原路径集合 | 已解决：通用协调器回归通过 |
| [CF-005](#cf-005-共享候选阻塞本任务关闭) | P2 | 其他参与者候选执行阻塞本任务关闭 | 普通延后关闭已解决，续修继承成员的检查提示待改进 |
| [CF-006](#cf-006-启动失败后恢复路径分散) | P2 | start-failed 的重开与提交路径难发现 | 已解决：恢复回执回归通过 |
| [CF-007](#cf-007-预览和诊断入口难发现) | P2 | 预览位置参数和诊断入口难发现 | 已解决：过程驱动通过 |
| [CF-008](#cf-008-插件输出与加载版本) | P2 | 关闭后 JSON 错误、状态过大、热更新版本不明 | 已解决：桥接与实际SDK检查通过 |
| [CF-009](#cf-009-工具计划的默认资源申报) | P2 | 小范围工具计划的默认额度与低内存排队 | 已解决：资源准入回归通过 |
| [CF-010](#cf-010-等待结束回执过大) | P2 | 等待结束回执重复输出整份证据 | 已加 Run、路径及产品阶段摘要 |
| [CF-011](#cf-011-独立检查等待共享编辑屏障) | P1 | 已就绪工具检查等待产品开发闭合 | 已限定成员预检；宿主执行仍共享最终冻结 |
| [CF-012](#cf-012-观察等待默认超时导致模型轮询) | P2 | 观察等待固定超时，造成重复模型调用 | 已收敛准备阶段和重复锁提示 |
| [CF-013](#cf-013-共享资源的键级编辑与提交粒度不闭合) | P1 | 语言键事务可合并，提交仍以整文件授权 | 精确键提交已用；租约错误会给出具体路径 |
| [CF-014](#cf-014-候选环境失配没有字段差异) | P2 | 环境校验拒绝时缺少具体变化字段 | 已在候选入口报告变化字段 |
| [CF-015](#cf-015-模块计划无法声明临时定向验证) | P2 | 模块计划必须选择正式 CTest，无法只声明临时验证 | 支持独立临时验证声明，已实测复用产品配置 |
| [CF-016](#cf-016-候选回收与人工验收登记存在竞争) | P1 | 已通过候选在人工验收登记前被回收 | 已实现：计划和进行中验收有界保留 |
| [CF-017](#cf-017-构建前缺少疑似重复构建提醒) | P2 | 未核对既有产物便提交构建，建议在执行前提示可复用候选 | 已加当前保存候选的输入匹配提示 |
| [CF-018](#cf-018-固定内存估算限制编译并行且缺少动态调整) | P2 | 普通与重型编译统一按固定内存成本估算，低申报使整轮维持单路 | 已在实际 Run 观察 3、4、12 路派发 |
| [CF-019](#cf-019-应用全量被扩大为工具回归并阻断产物打包) | P1 | Agent 将应用 full 扩大为 full,tools，混合失败阻止独立通过的产品产物打包 | 已加独立证据判定；无法拆分的历史记录仍拒绝 |
| [CF-020](#cf-020-验收产物路径拒绝缺少修正示例) | P2 | CandidateRun 产物路径误用后，错误回执未说明 runtime 相对路径 | 已提示 runtime 相对路径示例 |
| [CF-021](#cf-021-协作提交无法直接保存空验收记录) | P2 | 提交规则允许空 verify，协作 commit 仍要求有差异的路径 | 已加空验收提交，隔离暂存区场景通过 |
| [CF-022](#cf-022-冻结前空白检查遗漏未跟踪的新文件) | P2 | 新文件的空白问题到冻结后提交才暴露 | 已覆盖，隔离样本验证不暂存 |
| [CF-023](#cf-023-dsh-插件精确版本限制阻止宿主升级) | P1 | DSH 宿主升级后，协作插件因精确版本限制拒载 | 已通过本机预检器对照 |
| [CF-024](#cf-024-同一候选槽的局部续修重编多个宿主模块) | P2 | 局部续修后出现多组宿主源码重新编译 | 同内容 PowerShell 换路径已通过快照回放，已收窄 Dock 模板依赖，日历对照已澄清，渲染头依赖待收窄 |
| [CF-025](#cf-025-文件观察提前结束) | P2 | 前序候选的文件仍有待提交改动，文件观察已返回可认领 | 已检查脏路径与编辑窗口；隔离观察通过 |
| [CF-026](#cf-026-打包脚本变更阻止复验已保存候选) | P2 | 无编译复验要求当前检出的打包脚本与旧候选一致 | 已限定无编译复验的打包文件差异 |
| [CF-027](#cf-027-常规页低频状态预览按控件序号定位) | P2 | 共用模块提示插入后，常规页预览在首项中止 | 已解决：深浅预览各导出 13 张 |
| [CF-028](#cf-028-steam-打包将两种程序集布局误判为桥接程序过期) | P0 | 已通过的 Release 候选因两种部署清单产生不同 EXE 哈希而无法打包 | 已解决：复用原候选并通过打包 |
| [CF-029](#cf-029-语言资源原子替换失败后缺少重试指引) | P2 | 语言键写入因原子替换失败退出，回执缺少同请求恢复指引 | 已给出原请求重试命令 |
| [CF-030](#cf-030-链接中断后复用不完整的候选程序) | P2 | 中断后复用不完整的程序和链接跟踪 | 已归档损坏链接状态并保留对象 |
| [CF-031](#cf-031-共同续修采用早先等待进程的工具链) | P1 | 已就绪成员的等待进程可以用不同于最后一位提交者的工具链启动构建 | 已核对计划与提交进程的工具链选择 |
| [CF-032](#cf-032-已激活候选缺少显式回退入口) | P1 | 用户要求恢复上一轮运行文件时需要重新构建 | 已加显式回退入口，桌面运行态待实测 |
| [CF-033](#cf-033-候选重编已知失败的共享源码) | P2 | 后提交候选包含同一未修正的依赖错误 | 同输入续修有提示；跨批依赖判定仍待证据 |
| [CF-034](#cf-034-首次激活时宿主控制窗口不可用) | P2 | 构建通过后，运行中的宿主暂时无法通过控制窗口正常退出 | 已加限时等待和同 Run 补切指令 |
| [CF-035](#cf-035-共同-run-的验收入口未提示按批次绑定) | P2 | 共同 Run 的参与者无法直接从 Run 入口绑定验收 | 已解析成员检查点或提示原批次 |
| [CF-036](#cf-036-codex-跨对话等待返回通用错误) | P2 | 统筹对话无法通过 Codex 应用等待多个已登记对话 | 当前即时复测成功；原间歇错误根因未定 |
| [CF-037](#cf-037-旧需求修订随续修继承后阻塞冻结) | P1 | 续修继承其他成员过期的需求修订，冻结错误缺少成员信息 | 原批次已恢复，诊断改进待处理 |
| [CF-038](#cf-038-同批其他测试失败阻止登记实机反馈) | P2 | 本任务的构建、定向测试与实机均有证据，其他成员的测试失败使验收入口无法记录 | 已用独立 `verify` 归档，验收入口待调整 |
| [CF-039](#cf-039-续修成员缺少本轮计划时返回属性错误) | P2 | 已有编辑登记的成员再次调用关联过的续修时，缺少计划会返回属性错误 | 已复用登记和失败来源，CLI 提示待改进 |
| [CF-040](#cf-040-产物已保存后激活时无法定位公共-git-目录) | P1 | 标准构建保存产物后，激活前的 Git 查询失败，跳过后续定向测试 | 已保存原编译检查点，根因待核实 |
| [CF-042](#cf-042-续修成员通过验证后缺少-git-检查点) | P2 | 同一续修候选通过后，未修改源码的成员需要另开编辑窗口才能提交 | 复用原构建，补齐提交检查点 |
| [CF-043](#cf-043-切换候选时追踪等待失去已保存结果) | P2 | 激活切换宿主时性能追踪等待超时，需按 Session 从缓存取回 | 已取回原追踪，等待入口待改进 |
| [CF-044](#cf-044-共用本地化检查捕获独立组件中间态) | P2 | 独立组件尚在编辑时被宿主候选捕获，本地化检查报告该组件的中间状态 | 后续组件提交已补齐引用，合并到既有共同续修复验 |
| [CF-045](#cf-045-历史任务累积后阻断新任务登记) | P1 | 历史任务累积后阻断新任务登记，在线状态超出 DSH 读取预算 | 归档压力策略及 DSH、网页看板隔离验证通过，待 DSH Host 加载验证 |
| [CF-046](#cf-046-验收反馈中的右尖括号触发批处理重定向) | P2 | PowerShell 调用批处理入口时，反馈文本中的右尖括号触发重定向 | 已确认，改述反馈后登记成功 |
| [CF-047](#cf-047-候选槽切换后无法续读已完成批次) | P2 | 续接 wait 报候选槽变化，status 仍能读取原批次通过结果 | 已核对归档并提交，等待入口待处理 |
| [CF-049](#cf-049-windowsapps-powershell-7-别名启动失败后回退-ps51-缺少-ulong) | P1 | Store 版 PowerShell 7 别名启动失败后回退到不兼容 `[ulong]` 的 PowerShell 5.1 | 已确认，环境变量固定真实路径可恢复，入口待修复 |

### 2026-11-21 处理与证据

- 续修批次 `8ea145b4d4ce4b3297972b5d9ee5449b`、Run `502e5ee8e5bc4cab9b57b9a9c59cb3f4` 完成标准 Release、激活及 `behavior_manifest`，保存在 `d6a0e96f`。测试日志第 1 行记录复用产品配置，测试阶段没有再次运行主配置。产品阶段自带的独立辅助目标仍按原入口配置。原五项定向结果和两次 Run 均保留。观察旧批次、拒绝带现有 Run 的 `invoke`、检查独立输出租约也已通过隔离验证。
- 首轮批次 `6fbdcc3a7c6e463e950ead7d23c924eb`、Run `553a3760150e41f6a226103e6a690f93` 标准 Release、激活和五项定向测试均通过，以 `06c017ed1` 保存。本机 EXE 与激活回执 SHA-256 一致。CF-015 的配置复用首轮回退，两个日志各有一次主配置。缓存和 CTest 清单哈希一致，私有计划重新序列化后的字节哈希与请求不同。续修保留冻结计划原字节和哈希校验，使用原槽补验。
- CF-012、025。首轮归档后的 `begin` 两次报告独立执行持有 `build.lock`，记录中的 owner 退出后原 Task 成功进入批次 `8ea145b4d4ce4b3297972b5d9ee5449b`。窗口观察现在覆盖该租约；旧批次回执仍可读取并与新编辑区分，传入既有 Run 的 `invoke` 会拒绝提交。
- CF-024、033。日历两份快照只有 `calendar_ics.cpp` 内容不同，工具上下文一致。首轮在 C3861 停止，日志没有列出 WinUI 的 `settings_ipc_backends.cpp`、`App.xaml.cpp` 与 `cmake_pch.cxx`；第二轮才报出这些编译单元。这对日志能证明编译到达的阶段不同。CF-033 的两个 C2039 日志虽同指 `IconLibrarySnapshot`，快照中的 `src/app/app.h` 字节哈希也不同，不能以整树或报错文件哈希证明依赖相同。继续保留跨批失败指纹缺口。
- CF-019、032。隔离样本验证混合结果中应用通过、应用失败的门禁差异，以及回退拒绝错误当前 Run、从激活备份恢复已回收运行文件、保留数据和最新捕获时间。真实桌面运行态留待实测。
- Task `resolve-collaboration-feedback-20261121`。CF-003、010、015、021、022、025、030 的临时夹具在忽略目录 `.codex-probes/resolve-collaboration-feedback-20261121/`。验证了前序补录的未知起点、空提交保留暂存区和幂等重试、失败回执的产品日志、模块声明保留产品构建、跟踪与未跟踪文件空白、脏路径及干净路径等待，以及不完整程序与链接跟踪的归档。临时夹具不加入 CTest。
- CF-001、002。本次调用的三个诊断探针通过，原件 `.build/collaboration/diagnose-7e2422c9752f48a0b546b0788cfa735d/`。该结果适用于本次调用；原 DSH 父 Job 和原受限调用仍须在对应上下文复测。没有修改 ACL 或沙箱配置。
- CF-018。已有 Run `c5b42bd5c237467aa22e089f0b3fb47c` 的 `compile-scheduling` 观察包含重型命令 3 路、补充 2304 MiB 后 4 路、普通命令补充 2048 MiB 后 12 路。该 Run 的产品构建和测试通过；没有为记录重跑，也未测量独立编译提速或压低首次申报。
- CF-036。六个本地项目对话的 `wait_threads(timeoutMs=0)` 返回 `turnCompleted` 和一条完成结果，未返回通用错误。该次即时查询没有复现原 11 月 19 日问题；原六个目标的有界等待和内部失败阶段仍未核实。工作区交接和批次等待路径继续可用。


### CF-001 持久执行器被父 Job 拒绝

- **原始反馈**：`scripts/build.bat`、`ready-and-wait` 返回 `Persistent worker launch was refused by the parent Job. No non-persistent fallback or build was started; the request is retained.`；startup JSON 中 `scriptStarted:false`，原生 `Start` 报“拒绝访问”。同一时期另一参与者 `store-deelevation` 的候选可构建并激活（报告时间 14:35），提示启动上下文存在差异，不能据此断定整个构建系统不可用。
- **影响**：报告会话未完成标准 Release 和本检出激活，改动只能标记 `try`；独立诊断编译未改变运行界面。额外诊断和重复尝试增加时间与 token，具体数值待补。
- **源码确认**：`build_entry.ps1` 使用 `CREATE_BREAKAWAY_FROM_JOB`，访问拒绝时保留失败；此路径不自动退化。父 Job 是否允许脱离由调用环境决定，见 [Microsoft 进程创建标志](https://learn.microsoft.com/en-us/windows/win32/procthread/process-creation-flags)。
- **处理方向**：通用环境诊断和恢复回执；由支持的适配器 Host 显式调用标准后台 `ready`，或在允许脱离的外部终端继续。默认持久执行、租约、日志与 Job 归属保留。DSH Host 本身若同样受限，仍须调整宿主执行环境；不得把提示完善算作该环境已修复。

- **Codex 共同候选续证（2026-11-19）**：`architecture-first-six-coordination` 批次 `ae006c2d60d146e0b697fc0ab11f5eca` 修订 0 返回 `Persistent batch submission failed: `，Run ID 为空，输入核对未启动。相同调用环境的 `scripts/build.bat diagnose` 回报父 Job 拒绝持久执行器，证据在 `.build/collaboration/diagnose-e43a3412233f457c87745ed41aa2cf5f/`。保留原批次，外层执行环境诊断通过后沿用共享续修与原测试范围。

- **Workshop Manager 参与者续证（2026-11-19）**：Task `architecture-remaining-tooling`，批次 `c512788a34ee4c24892cdf66bfd6d180`。`scripts/build.bat diagnose` 的写探针通过，持久执行器被父 Job 拒绝，首个启动证据为 `.build/collaboration/diagnose-0e38bba4790b4f518dfd432609df0caf/stdout.log.startup-1.json`。本参与者交接源码、计划和已知环境限制，由具备持久执行能力的统筹入口提交共同候选。

- **同批参与者与执行结果（2026-11-19）**：下列 Task 的既有 `scripts/build.bat diagnose` 回执均记录写探针通过、父 Job 拒绝持久启动。已核对各目录中的 `stdout.log.startup-1.json` 均为 `scriptStarted:false`。统筹从通过启动诊断的调用上下文提交同一批次，Run `915ac4ab99264af2b44a4dd9ab694196` 完成标准 Release、激活和 14 项定向测试。受限调用上下文仍按原方式交接给具备持久启动能力的执行者。
  - `architecture-remaining-settings` · `.build/collaboration/diagnose-21b87e5c1702440b8ca9b5dc663d1a8c/`
  - `architecture-remaining-lua` · `.build/collaboration/diagnose-1eff6ddbfe2848c287dc18a7e087c4c8/`
  - `architecture-remaining-drag-widgets` · `.build/collaboration/diagnose-b47707fb8ea94a448c3c5552099d7c1e/`
  - `architecture-remaining-runtime-utilities` · `.build/collaboration/diagnose-43c1aa1acb1d42a18b45189ae8168080/`
  - `architecture-remaining-render` · `.build/collaboration/diagnose-5bad187f4a87486ca2ad7e1f02d8f6cd/`

### CF-002 生成目录被沙箱拒写

- 2026-12-20，`compact-scroll-list` 在批次 `570325588ed0465788cf710415f5b849` 执行 `ready-and-wait` 时收到 `Access to the path 'D:\Code\Other\SnowDesktop\.git\snowdesktop-execution\budget.lock' is denied.`。回执中 `runId` 和 `recovery` 均为空，未启动编译。已保留原计划并在获准环境登记续修 `91d4f07274b84c86a89257178cc4e58c`，需重新认领、声明计划并提交。建议在冻结前检查提交者的执行锁写权限。

- **归档回执复用（2026-12-19）**：`dock-popup-delete-frame` 批次 `c11f7fee6e8f44a999d73294a1eff007` 因 `budget.lock` 拒写而未创建 Run。获准环境再次执行同批次 `ready-and-wait` 只返回原失败，已通过 `repair` 转入 `484b1c8a0ae04a9183a03ab071d41f7a`。建议此类回执直接提示在可写环境续修。

- **回执续证（2026-12-19）**：`tray-double-open` 的 `ready-and-wait` 批次 `39ae9d39561d4902891c2ee550b63720` 在创建 Run 前失败。精简回执已保留 `.git\snowdesktop-execution\budget.lock` 的 “Access to the path … is denied.”，仍需重新登记续修。已转入获准上下文的批次 `84a9ab4789bc4cd3bfdf3c3beee72db6`。建议在冻结前检查提交方对执行锁的访问权限。
- **原始反馈**：`task-stage` 写 `.build/collaboration/state.lock` 及 `Set-Content .build/...` 被拒；给 `.build` 和协调目录增加当前用户 FullControl ACE 后，confined 调用仍失败，切到 full access 后成功。报告者称 ACL 诊断技能提示 `verify_original_confined_operation`，实际原操作仍未通过。
- **影响**：协调登记中断，多次权限探测无效，并留下需回滚的权限修改。
- **证据边界**：原始 ACL、沙箱策略和回滚脚本路径待补；该报告支持继续区分 ACL 与沙箱层，不能仅凭拒绝访问推定 ACL 根因。
- **处理方向**：诊断在原调用上下文验证唯一临时文件写入，明确 Host 与工具沙箱权限不能互相证明；拒绝时提示检查 writable roots、使用已获授权的完整权限上下文或外部终端。仓库工具不自动修改 ACL；DSH 的沙箱放行仍属宿主职责。

- **共同候选写入拒绝续证（2026-11-19）**：`architecture-six-06-widget-package` 的原 `ready-and-wait` 前台 stderr 报 `.git/snowdesktop-execution/budget.lock` Access denied。首批 `ae006c2d60d146e0b697fc0ab11f5eca` 修订 0 保存为失败，`runId=null`，精简与完整批次回执的 `Persistent batch submission failed: ` 均缺底层错误。用户批准的受管外层环境重试后成功创建 Run `0ea248e67599439989fe983266b2fcd6`。受管只读 `.git` 和单独的持久进程启动诊断分别见本条与 CF-001，无需改 ACL。后续应在提交失败的归档回执保留 stderr 上下文。

- **回执更新（2026-12-20）**  menu-letter-access 首批 23b6b07f22d3458a811f632986525916 的 ready-and-wait 在 Run 创建前失败。精简回执已保留原错误 “Access to the path …\.git\snowdesktop-execution\budget.lock is denied.”，recovery 仍为 null。已按手册重开 c6108c0f6c0641da8ee720a864622eec，后续可在提交前提示 .git 写权限要求。

### CF-003 任务关闭后同会话无法继续

- **弹窗尺寸过渡实测补录（2026-11-19）**：原 Task `task-f08b7fa0dc184b2bb72060126c73a696` 关闭后，用户对「快捷访问」原位预览回复「实际观感可以接收」。Task `popup-quick-access-visual-20261119` 核对批次 `10342c557b8b418b9e5c319fb36c5465` 修订 0、Run `160e3f59103f467d9b146a087970e686`，确认保存候选、激活回执和当前运行路径的 EXE 哈希一致。原 Task 已关闭，本 Task 缺少原批次成员资格，未调用 `acceptance-start`。本地 `verify` 记录反馈，验收起点未知，复用原构建。总表第 10 项有待回填的验收记录，保留其他任务正在编辑的总表。

- **整树校验实测补录（2026-11-18）**：原 Task `task-8500e8ba3ef941eab3637c9875217be3` 关闭后，用户对移除与添加卡片回复「没问题」。后继 Task `task-b840db32d64a46a59ee07001c0df18b1` 核对本机和保存候选 Run `2f4a8220a8364fb6a2d8f8a3e45c5c31` 的 EXE 哈希，以及测试组件 1.0.1 的部署脚本。沿用 verify 提交补录实测。当前布局任务将保持原 Task 活跃至验收。

- **跨聊天接手验收（2026-11-18，源码确认）**：任务 `code-health-04-component-packages` 接手 `task-8500e8ba3ef941eab3637c9875217be3` 已冻结的批次 `d50470c64fd749f290cb0322b12d104b` 修订 0 和 Run `2a9e6535be694361ad7eca9c4e8fe7b7`。`Start-TaskAcceptance` 只接受原批次成员，`Start-RunAcceptance` 同样校验原请求 Task，无法用新负责人的登记绑定已激活候选。未调用已知会拒绝的命令。以 `bfb0c0d1` 绑定用户反馈和原运行身份。后继验收关联及无历史起点的补录仍待处理。

- **视图转场实测补录（2026-11-18）**　用户对桌面「组件 API 测试」的颜色切换、移除和添加三步回复「没问题」。后继 Task `task-8500e8ba3ef941eab3637c9875217be3` 核对实际运行的 Run `7595dbbf19f64fbe8ef887806b089361`、本机 EXE 哈希和组件 `3ac44a679` 的部署文件。沿用 `verify` 提交记录反馈及文件身份，验收起点未知。原候选成员要求及后继补录缺口仍待处理。

- **通知计划实测补录（2026-11-18）**：Task `code-health-8` 关闭后，用户对重启后预约通知投递场景回复「测试通过」。后继 Task `task-972b9eca9efe40778dc851dcdfce222c` 核对原批次 `751ee068e3fa46439d9f69e4b5d5c99b` 修订 0、Run `7595dbbf19f64fbe8ef887806b089361`，本地 EXE、保存候选与激活回执的 SHA-256 一致。源码仍要求原候选成员为活跃任务，因此用 `verify` 提交补录反馈，未执行已知会被拒绝的验收命令。后继关联及历史起点未知的验收补录入口仍待实现。

- **快捷导航外框验收补录（2026-11-15）**：实现 Task `task-36d46c6113de48faac177538597573dd` 关闭后，用户确认外框在展开和收起时都跟随面板。后继 Task `task-45798df55a754d0d927ec28648657bf6` 核对批次 `5e685b6473264dfd9d7d99290f753259` 修订 0 和 Run `5a5239b3ba44481aafe18adbb4456f22`，保存的候选 EXE、激活回执和本地 Release EXE 的 SHA-256 一致。源码仍要求原候选成员为活跃任务，后继任务无法通过 `acceptance-start` 绑定该候选。本次以 `verify` 提交记录用户反馈及运行文件身份，无需重编或重测。后继验收关联及无历史起点的补录入口仍待实现。
- **滚轮音量提示验收补录（2026-11-15）**：`music-volume-wheel-popup` 关闭后收到用户反馈「实测通过」。后继 Task `task-1769c78936524282a92749b07cd74047` 核对原批次 `c422b6989dce4cf2adac91038e4d001a` 修订 0、Run `f5d9abba2aa64a3facd830fcc0fc42a8`。保存的运行文件、激活回执和本地 Release 可执行文件的 SHA-256 一致。源码确认 `acceptance-start` 仍要求活跃任务及原候选成员资格。后继任务将用户反馈与原构建绑定到 `verify` 提交，保留验收起点未知的事实。这次只处理记录，无需重编或重测。
- **后继任务验收关联缺口（源码确认）**：2026-11-05，托盘实现 Task `task-3ce5856630f8469dad256d8d3b1e8fde` 已关闭，用户随后明确反馈固定托盘与展开面板中键均正常。`task-new` 正常创建验证 Task `task-5ae4d391375140a7a5fe6ba92e8e8f05`，保留前序与 continuationRoot；但 `build_manager.ps1` 禁止关闭的 Task 登记验收，`Start-TaskAcceptance` 又只接受候选原成员，`Start-RunAcceptance` 要求原请求 task 完全相同，均未解析后继关系。此为源码确认，没有提交已知会失败的验收命令。本次在独立 verify 提交和忽略任务记录中绑定用户原话、候选 `b85ab212`、Run `772b51ec3d9e4d428ee21e0c51f9e499` 及匹配的运行文件哈希，不补造历史验收起点、不创建新产品候选或重跑构建。下一步应支持同一 continuationRoot 下的可审查验收关联，并保留原需求修订及产物校验；原 task-new 登记修复仍有效。
- **后继验收补录（2026-11-07）**：Lua 首帧修复 Task `task-4932f8440e3045d98b477fc4ba7ef362` 关闭后，用户重启确认内容与毛玻璃一起显示、首次异步刷新无闪空。后继 Task `task-20ff05487820495c83fe414b7d58c96a` 核对批次 `1cc4f84ab406479785f40b62d9b09b74`、Run `7adb4dc5ee9b437e9c83b1a46c369280` 及保存、激活与当前 EXE 哈希一致。现有入口仍要求原任务关联，此为源码确认。事后验收保存在独立 verify 提交及 `.codex-probes/lua-startup-glass/user-verification.json`，复用原候选与回归结果。后继关联与无历史起点的补录入口待实现。
- **原始反馈**：关闭任务后，新增“可见性改到管理页”“名称改 VPN”需求，`open/begin` 报 `Task ID is closed; use a new ID for a new task`。插件没有下一任务入口，只能创建新 teammate，重复整轮登记、实现、提交和汇报。
- **源码确认**：旧插件直接用 Agent 身份哈希作为唯一任务 ID；通用协调器拒绝复活已关闭 ID。
- **处理方向**：在通用协调器增加 `task-new`，保留旧任务和连续关系；适配器在明确命名的新工作开始时调用，不因心跳自动新建。新任务必须重新取得编辑权；正常会话恢复和急件定位跟随当前任务。

### CF-004 claim 替换语义不明显

- **原始反馈**：第一次认领 27 个路径，第二次只认领一个文件，原集合被替换，随后写入报 `Unclaimed write path`。
- **源码确认**：`Set-Ownership` 整体替换 `ownedFiles`，旧回执未提示替换语义。
- **处理方向**：通用 CLI 增加 `-Add`，保留默认替换的兼容行为；回执明确模式和完整集合。DSH 默认追加，显式 `claimMode=set` 才替换；新增脏路径仍须审阅并显式接手。
- **续证（2026-12-15）**　Task `kitten-pounce` 在批次 `0ccab69ae85e44e2ae818899df6b3afc` 补认领单个文件时漏传 `-Add`。Run `a6eac71ae7924146abc4bbdd95fe1471` 的七项输入均在计划内，但提交时返回 `Unclaimed commit path: src/app/widgets/lua_floating_windows.cpp`。同任务下一批核对改动后用完整清单和 `-AdoptExistingChanges` 恢复，提交 `937d36e7c`，未为此重编。现有回执已标注替换语义。可考虑在就绪时提示历史归属仍是自己、却不在本次提交范围内的改动。

### CF-005 共享候选阻塞本任务关闭

- **原始反馈**：`task-close` 报 `Close only after the captured candidate attempts have ended.` 或 `Close only after the edit batch has ended; task-close never cancels their Runs.`。报告者启动失败后，其他任务在同一逻辑批次续修并测试，本任务仍不能关闭。
- **影响**：已结束本地工作的参与者被共享执行拖住，增加等待与状态调用。
- **处理方向**：通用 `task-close -DeferBatchResult` 允许已结束编辑且通过自身检查、已提交/交接路径的参与者关闭 Task，记录待归档批次，保留共享候选和 Run。仍在编辑、检查未通过或人工验收区间未结束时继续拒绝。
- **续修继承（2026-12-22，CLI 实测）**　Task `task-d84f2c76f9a244e28f97434f51a862c7` 在批次 `bb511884011c4043816df5a042f8b0ad` 的 Run `7f4af474bafd4b73952d0f977c3a9cc7` 通过本任务四项检查并提交 `37ef5c1af`。其他成员续修时，批次 `33826b5dc474447d8404ad4eb158b69d` 将本任务继承为修订 1，状态为 `finished`、检查为 `pending`，没有认领文件。`task-close -DeferBatchResult` 返回 `Deferred closure requires your own finished edit and passed check; no editing authority was removed.`。另查修订并执行 `check` 后通过，未因此重编。建议拒绝回执直接给出待检查的批次、修订及对应只读检查命令，保留新输入检查。

### CF-006 启动失败后恢复路径分散

- **原始反馈**：start-failed 后参与者已 finished，不能再次 ready；重试需 begin、按新修订 claim/adopt、重新 plan。旧批次又仍可用于未变化的冻结 checkpoint 提交，恢复知识分散在手册各处。
- **处理方向**：在 Run 与共同批次失败回执附诊断命令、重开命令和新旧批次用途说明；插件直接呈现通用结果。先修复启动环境，再显式提交新尝试；不自动重放原请求。

### CF-007 预览和诊断入口难发现

- **原始反馈**：原生预览要求包含 EXE 的 14/16/18/19 项参数；空背景在部分调用方式下丢失。设置预览同样靠位置参数且无 help，报告者通过源码拼命令。
- **影响**：增加源码读取、参数试错和无关验证成本。
- **处理方向**：`scripts/preview.bat` 提供命名参数、help 和 `-DryRun`，统一封装原生/控制面板、设置预览和已有本地化契约测试；显式选择现有运行文件，不为预览自动编译。环境诊断入口见 CF-001/002，步骤统一写入脚本手册。
- **本地化诊断补充（2026-12-10）**：Task `startup-access-denied` 在批次 `875f33b147da4bf584ef13c3b4b45c0f` 修订 0 执行 `scripts/preview.bat localization`，默认选中 11 月 6 日的 Release 测试程序，报开发模板 `missing widget locale de-DE` 等 12 条错误。当前测试源码自 `0191ac785` 起允许开发模板只提供 `en-US`。通过 `-Executable` 指定 12 月 8 日的现有共同候选测试程序，同一源码目录检查通过，无需重编。建议诊断回执显示实际测试程序路径和身份，方便区分陈旧程序与语言契约失败。

### CF-008 插件输出与加载版本

- **原始反馈**：任务关闭后 progress 报 `invalid output: value is not lossless JSON`；status 单次约 400 KB，被写入临时文件；热更新期间曾把旧工具行为当成新版。
- **源码确认**：关闭后的 progress 直接返回 `undefined`，Host 对其 `JSON.stringify` 的结果不是要求的 JSON 字符串。status 直接输出全量协调器状态。
- **处理方向**：关闭后的 progress 返回结构化状态；最终摘要通过 close 写入。通用 `status -Compact` 限制批次、成员、路径及事件投影，DSH 默认使用，仍可显式读取 full。每次工具回执附实际加载的 `pluginVersion`；包版本和已加载版本分别核对。

### CF-009 工具计划的默认资源申报

- **发现**：2026-11-04，本任务首个候选 `9729ab29845d45a2897043ce11554351`，Run `50865e604a2d4d768cdfef892e4153b2`。
- **实测**：19 项工具检查默认申请 18 CPU 槽 / 3072 MiB；准入记录显示余量要求 4027 MiB、可用物理内存约 4.6 GiB，等待原因为 `memory-headroom`。随后可用内存曾降至约 3.3 GiB。任务显式取消后保留 cancelled 结果，未完成编译/测试；之后系统可用内存恢复至约 10 GiB。
- **本轮修复**：小范围工具计划在 plan 阶段冻结独占默认工具额度，最多 2 GiB 内存，低内存可降至 1 GiB，并保持单编译进程。CPU 保留既有默认以兼容 CTest 的 `PROCESSORS`，可按测试需要显式降低。回执显示实际资源申报、可用余量及内存等待判断；产品预算、显式覆盖、共享批次按最大真实需求合并和安全余量保留。当前机器的工具默认为 18 CPU / 2048 MiB / 1 编译进程；`build_resource_budget` 已验证合成低余量工具准入、原产品预算、共享容量与取消边界。

- **显式 CPU 额度预检续证（2026-12-09）**：Task `task-0e2ddd0974784934ae547ab16aeb93b5`，批次 `eeb4d9e1b5e74607bfc0ce4ef8630e0c` 修订 0，Run `d8f1e5a927874253b61ddeed11b9b828`。CLI `plan` 接受 `-ResourceCpuSlots 2`，随后 Release 构建、激活及测试目标编译成功。`behavior_settings-host` 启动前报 `Weighted CPU budget is below or incompatible with the declared CTest PROCESSORS for behavior_settings-host; no test execution started.`，同候选的 Release CTest 清单声明 `PROCESSORS=3`。改以 3 槽无编译补验 `5c030617742a42309e523d84e729b018`，但同行 Run `7daf5326bc16477cae3cd14664a4b94b` 更新候选槽后返回 `Verification candidate slot changed; use a matching new baseline.`。保留标准构建和前一候选的定向通过记录。本轮未为反馈重新构建。P2，已确认。后续在 `plan` 或冻结时按已知 CTest 权重反馈最低 CPU 槽数，权重不可用时尽早标明预检缺口。

### CF-010 等待结束回执过大

- **编译中断恢复（2026-12-22）**。Task `ime-switch-probe` 的批次 `689cfdf1bd964cbebb2891b899b27668` 仍显示 `building`，`run status 2e6c35bcb88a482dbb0b426ee05307cd` 已报告 `interrupted`、`ownerState: exited`。核对执行者和子进程均已退出后，`recover -Batch … -ConfirmStopped` 成功归档，单人回执有 279 行。`repair` 已将未完成计划带入 `abac67f0ba174760ae7d9fdfd8a0ab9a`。建议批次摘要提示已中断的 Run，恢复回执默认只列状态和原件路径。未为反馈重跑。

- **无参状态查询续证（2026-12-12）**。Task `file-drop-live-placeholders-1212` 在核对前序批次 `2d02523dffef4090a0a7271f75c82fb9` 的共享路径时调用 `scripts/build.bat status`，回执展开历史账本并被工具截断（chunk `b14b32`）。后续使用 `status -Batch` 确认边界，已在新批次 `da15e45596474ab9bd218a7e6cec7595` 继续工作。建议无参查询默认只显示当前批次摘要，历史详情按需展开。

- **无参状态查询续证（2026-12-11）**。Task `task-0aaba718871743adbbc634711cf1aedb` 用 `scripts/build.bat status` 核对在建候选，回执展开历史账本并被工具截断。当时可见候选 `5b47dbc411df4450885bae2198b7b92c` 正在构建。后续沿用 `begin` 返回的批次 `2e0bd8e865864249bc2615e90ce56402` 和原等待进程。无参入口默认精简仍待处理，未为反馈增加构建。

- **无参状态查询续证（2026-12-11）**。Task `layout-save-failure-notice` 用 `scripts/build.bat status` 核对共同候选，回执展开历史账本并被工具截断。当时可见候选 `2371b5cf9a514843aeb2daf723f37193` 正在构建。改用 `status layout-save-failure-notice -Batch 09763dd82d7e4c4daed5f3beb017f71a` 读取本任务和活动候选摘要。无参入口默认精简仍待处理，未为反馈增加构建。

- **无参状态查询续证（2026-12-11）**。Task `task-40cc1ed8346948cca031bef8ebec6ed0` 用 `scripts/build.bat status` 核对活动候选时，回执展开历史账本并被工具截断（chunk `267ae2`）。当时可见候选 `6d3706fad9364667b5b018aac4455db0` 正在构建。随后沿用本任务批次 `31d0d91b988d4301ac41d1b2ff19d23e` 的定向回执和原等待进程。共享反馈路径冲突期间保留了原任务旁证，归还后在同一任务合入。下一步仍是让无参状态默认精简，保留按需读取完整账本的入口。

- **位置参数未限定 Task 查询（2026-12-11）**：翻页菜单 Task `task-98b2b1c51e1c4a238303b45fbb00905f` 在续修批次 `c7fcf2ed4b2943d7afd0873157a56f3f` 修订 3 使用 `scripts/build.bat task-list <Task ID>` 读取修订。调用误把位置参数当作范围，CLI 接受后返回完整任务历史，工具截断回执（chunk `72c0a3`）。源码确认该入口仅以 `-Files` 限定范围。改用 `status ID -Batch` 的精简回执。后续可拒绝未使用的位置参数，并提示单 Task 查询入口。没有因此追加构建。

- **无参状态查询续证（2026-12-10）**。Task `win-d-multi-window-animation` 使用 `scripts/build.bat status` 核对活动候选，输出历史账本并被截断。`begin` 返回 `7fa554c1ad624afb8b0d00180bb53a8b`，随后定向 `status -Batch 7fa554c1ad624afb8b0d00180bb53a8b` 确认该批次正在编辑，候选 `d8c7a85e91974a3fbe5bf0937671e4df` 已冻结且在 Run `2eafe99daa784ff0bf2f874d0d74574a` 中构建。无参状态默认精简仍待处理，未为本条反馈执行构建。

- **无参状态查询续证（2026-12-09）**。Task `widget-source-switch-banner` 运行 `scripts/build.bat status` 核对共同候选，回执展开历史 Task 账本并被截断。当时共同编辑窗口为 `4bb482453bf94a1cb26aa9378d469a43`，活动候选为 `ffd57adcb1b3480580132d9aefb5eb8b`。后续沿用 `begin` 返回的批次和定向回执。无参状态默认精简仍待处理，未为反馈追加构建。

- **无参状态查询续证（2026-12-06）**。Task `widget-stack-menu-reorder` 用 `scripts/build.bat status` 核对共同候选，回执包含历史任务账本并被截断。随后沿用 `begin` 返回的批次 `2e407521536b46feb9ea823ec38ec469` 和定向协作回执。无参状态默认精简仍待处理，本条不追加构建。

- **无参状态查询续证（2026-12-06）**。Task `task-429e8fe02d32433abf73124e190fb0ad` 运行 `scripts/build.bat status` 核对共享候选，回执展开历史任务账本并被截断（chunk `c3add4`）。后续沿用 `begin` 返回的批次 `a463ef514aa84a2ab9dc0dfe5edc0ad9` 和限定 Task 的精简查询。无参状态默认精简仍待处理，本条未增加构建。

- **无参状态查询续证（2026-12-05）**。Task `tray-popup-child-click` 用 `scripts/build.bat status` 查看共同候选，回执展开历史账本并被截断（chunk `58c547`）。改查 `status radio-percent-20261205-a -Batch 7b2a8597474c4e40aa2fb1e4584e469c`，确认 Run `b083381868014bf6a8f79a78f3d440bc` 仍有同一源码文件的待提交修改。继续复用原候选回执和路径认领，未为反馈追加构建。

- **无参状态查询续证（2026-12-06）**。Task `desktop-open-with-menu` 核对共同候选时，`scripts/build.bat status` 返回当前批次 `933006c968b74c43bbf9ed716491a186`、活动候选及历史账本，回执被截断（chunk `57a39e3`）。当前批次和候选字段可直接决定加入现有批次，后续使用 `begin` 返回的批次编号。无参状态默认精简仍待处理，未为反馈追加构建。

- **定向测试证据续证（2026-12-05）**。Task `workshop-subscribedby-multi-account` 在中断后用 `status ID -Batch b27e116c45f74f4582fc396ceb95ce61 -Compact` 确认 Run `4a4648e6669a4d848984c69618633c48` 已通过。`evidence-list ID -Batch B -Compact` 确认两项测试通过，同时返回每项的完整依赖诊断，包括 `source-report-not-in-generated-project`。后续确认测试结果时仅投影测试名称、状态及耗时。保留完整诊断供后续排查，本轮未为此重跑。

- **无参状态查询续证（2026-12-04）**。Task `media-marquee-stutter` 使用 `scripts/build.bat status` 核对现有候选，回执展开历史任务账本并被截断。改用 `status -Batch 7b840dd9fa5f4bc7ae9651e61719667d` 核对该历史批次已结束及 Run `f1e473567546481a98479327acf53a9e` 的结果。无需为此重查全量状态或重跑构建。

- **本地化结果核对（2026-12-04）**。Task `fused-status-menu-scope` 的 `ready-and-wait` 精简回执已确认批次 `75c7754e29874c36a2a89552de0b94c6` 修订 0、Run `150969b098ad475db07784a26b1c2311` 构建和激活成功。为确认唯一测试名称读取完整 `coverage` 时，执行上下文和依赖明细使输出截断。改读 `coverage.completed` 后确认 `localization_contract` 通过，并匹配激活文件的 SHA-256。原回执仍记录 `source-report-not-in-generated-project`。根因待核实，本轮未复用或重跑测试。

- **候选核对续证（2026-12-03）**。Task `remove-exit-confirmation` 初次用 `scripts/build.bat status` 核对候选 `c8d576e8a8944cfb877707df9b76afde` 时，历史任务账本使工具回执截断。之后沿 `begin` 返回的批次 `67ac548d74764069967a0eca00b9fad1` 操作，后续核对使用指定批次回执。保留无参状态默认精简的处理项，无需为反馈重跑。

- **中断恢复的输出续证（2026-12-03）**。Task `dock-single-window-reversal-dec03` 的批次 `c97e9ec760754e06bfa847a427bd39cb`、Run `86daf815c3dd48269217f605342368a0` 在 Windows 报告 D 盘意外移除时中断。重启后 `run status` 的精简回执确认旧 owner 已退出且产品未执行，`recover -Batch … -ConfirmStopped` 正常归档，但输出 426 行，包括两个成员的完整冻结计划和校验。后续是否进入续修只需归档状态、Run 和原件路径，可让 `recover` 沿用已有精简约定。实际续修按原未执行计划推进，未为反馈追加构建。

- **中断恢复的输出续证（2026-12-11）**。Task `task-aa14d72dedcb4332bf6a3fe8229727dd` 的批次 `046d522ec54b449da51a7a35255919bd`、Run `e7e2faaba2074ad6badb3630396fd8da` 在 Windows 记录磁盘意外移除（disk 157）后中断。D 盘恢复后，`run status` 确认 `interrupted`、`ownerState: exited`，没有产品或激活回执。`recover -Batch … -ConfirmStopped` 成功归档，但回执展开六名参与者的完整计划和校验，原输出 1446 行（chunk `7d8a3e`），被截断。用 `repair` 继承原共享验证计划到 `550819e8357b46f4ba39861da63778e4`。精简归档回执仍待处理，未为记录另启构建。

- **全局状态输出续证（2026-12-03）**：Task `drag-preview-hover-navigation` 接入批次 `98d98ff30b5f43598904365d2a3a14fa` 前，`scripts/build.bat status` 输出包含任务账本历史，工具按上限截断。同一批次的 `status -Batch 98d98ff30b5f43598904365d2a3a14fa` 精简回执足以确认当前成员和候选；后续沿用批次入口。Task `island-edge-inset-20261203` 核对候选 `e51863f6ea29446b9d49fc9ea6179989` 时同样截断，后续直接使用登记返回的批次编号。无需为此重跑构建。下一步让无参状态默认返回精简回执，完整账本仍可按需查询。

- **定向验证证据续证（2026-12-02）** Task `task-c60ed34ee7d3440698319167eff026e1` 的 `ready-and-wait` 精简回执已确认批次 `23deccec74844622952909919bc3f347` 修订 2、Run `8f542bce06644542b63a0569c2a6f569` 的产品构建、激活和三项测试均通过。后续按通配属性投影 `coverage` 时，内嵌的执行上下文和 `source-report-not-in-generated-project` 明细再次使输出截断（chunk `49f14b`）。直接读取 `coverage.completed` 即确认测试名称和结果。无需重跑。后续查询应直接选这三个字段，依赖来源诊断保留在原回执中。

- **状态栏拖拽任务的全局状态输出（2026-12-02）**：Task `task-5e417e7919a34485a3139ab97398eff9` 初次为核对共同编辑窗口调用未限定范围的 `scripts/build.bat status`，回执包含任务账本历史，工具因输出上限截断。随后沿用 Task 定向状态和现有批次，未另开构建。此例保留全局入口与 Task 精简入口的区别。

- **无参状态查询（2026-12-02）**：Task `statusbar-percent-width` 在接入共同批次前执行 `scripts/build.bat status` 核对当前批次。回执包含整个任务历史，工具截断输出（chunk `8e62a7`）。后续用 `status statusbar-percent-width -Batch 53715c1c41a74814bbbee592e1e1c2e7` 的精简回执核对本任务和候选，未为此追加构建。无参调用的回执范围仍可收敛，完整历史可由 `-FullResult` 取得。

- **依赖观察续证（2026-12-01）** Task `task-464bf9246e6f4bb19a194ebfc92a2a9f` 批次 `2bb23e758f3b4599b01a040f541fc2fa` 修订 0、Run `9c6aecd7809e4b7489b31884faf97934` 的 `ready-and-wait` 精简回执正常。随后 Agent 为核对产物而投影整个 `coverage`，其中多个定向测试的 `source-report-not-in-generated-project` 明细使工具输出截断。缩小到产物哈希、激活字段和 `coverage.completed` 后确认标准 Release 和三项测试结果，未重复执行。依赖报告的归属原因仍待核实，后续可沿现有精简回执直接读取这三个窄字段。

- **语言键提交回执续证（2026-11-28）** Task `dock-monitor-profiles-window-titles` 在批次 `2abe74f6be4b498697f23067d98501df`、Run `a38a8b67819f4e22a5ad8468d63051f2` 用 `scripts/build.bat commit -ResourceRequests …` 成功保存 10 种语言。工具返回 838 行，逐个展开 160 个 `resourceKeys` 条目，客户端截断输出。通常只需提交哈希、文件数、键数和完整回执位置。资源提交精简投影待补，原命令和完整回执可用于审计。

- **构建与测试的验证字段（2026-11-20）**：Task `large-icon-help-path`、批次 `c4a3cb381983459c9fdbff318af30b72` 修订 0、Run `95d055f943c04757b323f8426ce2450e`。精简回执显示本地化契约测试通过。为核对 Release 和激活，Agent 随后投影批次结果中的整个 `coverage`，内嵌执行上下文使输出截断。仅读取 `productBuild.exitCode`、`activation.status` 和 `coverage.completed` 后确认构建、激活及一次测试通过。该测试的依赖报告仍含 `source-report-not-in-generated-project`，本轮未尝试复用测试证据。

- **产品编译失败回执（2026-11-19）**：Task `task-d303abaaffbb4e0cafd904a0798290d0` 的批次 `f95ea11f31334d0281b6f1a887568d84`、Run `2fab5ae480d342bc8c1899901d9f6e61` 经 `ready-and-wait` 返回失败，精简回执的 `error` 为空。归档 JSON 顶层 `logPath` 指向不存在的批次测试日志，实际 C2039 诊断在 `productBuild.logPath` 所指的 `.log.product.log`。本任务按产品日志完成定向续修。后续可在产品失败终态返回实际失败阶段及可读日志路径。未为反馈另跑构建。

- **批次观察终态（2026-11-19）**：Task `wcg-material-extraction` 为接入已冻结的共享源码，执行 `watch wait --condition result --batch c512788a34ee4c24892cdf66bfd6d180 --revision 0`。票据 `fd47e3c2d700235bc995382ae1bba953` 正确返回 Run `915ac4ab99264af2b44a4dd9ab694196` 通过，同时嵌入产品、测试和依赖观察原件，工具回执被截断（chunk `d622ae`）。从原回执确认终态后只核对目标 Git 路径并接续新批次，没有复查完整状态或重跑该候选。后续可让票据终态默认输出结果路径与计数。

- **Steam 打包前确认既有 Run（2026-11-19）**：Task `steam-beta-release-20261119` 执行 `scripts/build.bat run status -RunId ff076e13380e49e2bab7930d6408530c`，确认 Run 为 `passed`，同一回执输出 runner 文件清单和逐项目 MSBuild 遥测并被工具截断。发布预检改从原 Run 回执读取状态、输入摘要和产品构建结果，沿用既有 Release 产物，未重查完整状态或重新编译。单 Run 状态仍缺少默认精简输出。

- **Run 状态查询（2026-11-18）**：Task `code-health-2` 核对任务 4 的 Run `2a9e6535be694361ad7eca9c4e8fe7b7` 是否结束。`scripts/build.bat run status -RunId … -Compact` 返回 `A parameter cannot be found that matches parameter name 'Compact'`。默认查询确认通过，同时输出 5,451 行请求与阶段记录并被截断。后续使用精简批次回执或投影所需 Run 字段，未重交构建。Run 状态仍缺少精简选项。

- **源文件归属查询（2026-11-18）**：Task `code-health-8` 为确认正在回填的 `CODE_HEALTH.md` 归属运行 `scripts/build.bat task-list`，回执包含完整 Task 历史，工具输出被截断。源码确认该分支同时序列化完整任务数组与 `sourceChanges`。随后用 Git 确认前序任务已提交，再由批次 `751ee068e3fa46439d9f69e4b5d5c99b` 修订 0 的 `claim` 原子确认归属。可补按路径读取归属的窄回执，未重复查询或构建。

- **单任务状态查询（2026-11-16）**：Task `task-c4672fc2024d4b49b86093109d956516` 用 `scripts/build.bat status task-c4672fc2024d4b49b86093109d956516` 核对批次 `225f0675906f49d89daa16aa7d9a955d` 的编辑修订，回执仍包含全局历史并被工具截断（chunk `ae2715`）。已从批次成员和目标 Task 字段恢复修订，继续原批次，未为反馈重复查询或构建。单任务状态查询仍需要默认窄回执，完整历史按需读取。

- **工坊管理器定向编译终态（2026-11-15）**：Task `workshop-tag-shortcuts`、批次 `51db66e07c034a55bf500c67dcf7516b` 修订 0、Run `2dee1c34d3824199bf02e92a723e5810`。`run wait -Task workshop-tag-shortcuts -RunId 2dee1c34d3824199bf02e92a723e5810 -Seconds 60` 返回 `passed`，但同回执包含请求、runner 文件列表与全部阶段，工具记录 2029 行并截断（chunk `041dca`）。终态默认精简、完整历史另取的缺口仍存在。在后续调查中复用原记录，未重跑此请求。

- **毛玻璃路径认领冲突后的状态查询（2026-11-15）**：Task `task-b9ff6102968348489b9cabee59b69358`、批次 `08000882cb61448595c027f89c5699f0`、编辑修订 0。`claim` 因 `dock-rim-backdrop` 持有 `src/app/render/app_bitmap_cache.cpp` 被拒绝。随后的 `scripts/build.bat status -Batch 08000882cb61448595c027f89c5699f0` 返回全局任务历史，工具输出被截断（chunk `d63343`）。用 `current.batch.participants` 与相关 Task 字段的窄投影核对同批归属。复用上面的指定批次状态回执缺口，当时未重交构建。

- **等待非空批次释放租约（2026-11-15）**：Task `dock-liquid-glass-preset` 为批次 `158b9cbde5fb4b9ca6ceb0c948f73303` 等待现有执行者，用 `scripts/build.bat run wait -RunId 8cbc6a26035240dfaee1ecec50caeda5 -Seconds 45` 得到尚在运行的回执。工具捕获 2897 行请求、runner 文件和阶段记录后截断（chunk `cfd4f3`）。后续仅投影 Run 状态和终态字段，未提交新的执行请求。Run 等待的默认精简回执仍待处理。

- **Run 中断后的诊断回执（2026-11-13）**：Task `tray-menu-hover-popup`，批次 `1d39d51bf35648e784acdb91b9203d8c` 修订 0，Run `bf51917ebf3c41d8aadfca35dfadfd85`。工具会话失效后续接 `wait` 没有返回终态，`run status` 确认 `interrupted`、`ownerState: exited`，同时输出 4058 行并截断。已按原回执 `recover`，由续修批次 `ca7b49ddd3dd42b7978a3833698a3969` 复用候选编译槽。执行者退出原因待确认。Run 终态摘要和批次观察如何提示该终态仍待改进，未为反馈重现或另建 Run。
- **候选中断与等待续证（2026-12-03）**：Task `collection-renderer-menu-visibility-dec02`、批次 `36b770e2f95c4382bf43cfc66517a115`、Run `e44b4cd42371491dbcc813c83e1e1bdd`。原前台工具会话失效后，重接 `wait` 仍在等，`run status` 已返回精简的 `interrupted`、`ownerState: exited`。原产品日志 0 字节，Windows 进程查询确认记录中的所有者和构建入口均已退出。用 `recover` 保留原批次并通过 `repair` 恢复到 `23ad4c6a5e4843d99141fdc6507a8acb`。执行者退出机制待确认。下一步让批次等待报告已知的 Run 中断与原回执，减少额外查询。

- **定向测试结果的读取范围（2026-11-12）**：Task `fix-hidden-desktop-selection`、批次 `a0636dc6f15b469cbf6118978b822e68` 修订 0、Run `bff864dba7214013b178a708042df590`。`ready-and-wait` 的精简回执正常返回一项测试通过。随后 Agent 从批次 JSON 读取完整 `coverage` 并执行 `ConvertTo-Json -Depth 4`，内嵌的执行上下文和 `source-report-not-in-generated-project` 明细导致输出截断。核对状态时直接读取 `coverage.completed`，产物另读 `productBuild.exitCode` 与 `activation`。窄字段摘要可同时覆盖测试和产品构建。本次没有重复构建或测试，依赖报告的根因待核实。

- **指定批次的状态回执（2026-11-08）**：Task `dock-desktop-blur` 执行 `scripts/build.bat status -Batch 76b73a4d35c24415adbd5e6dff38c08a` 核对合成器文件归属时，返回包含全局 `tasks` 历史的状态。整对象以 Depth 3 投影后仍被工具截断。后续只投影 `current.batch.participants` 和 `activeCandidates.participants`，核对了候选 `d7c34e793bd344e19c56e369c1e793a7` 的文件归属，未重交构建。建议让指定批次状态提供窄回执并保留完整查询。此项涉及只读 `status`，不改变 `ready-and-wait` 精简结束回执的验证结论。

- **指定成员和批次的状态回执（2026-11-15）**：Task `grid-preview-hotkey`、批次 `f9b027a781ee4664a6aec14a2550b229` 修订 0。执行 `scripts/build.bat status grid-preview-hotkey -Batch f9b027a781ee4664a6aec14a2550b229` 确认共享文件归属，回执仍含全局 `tasks` 历史，序列化为 Depth 3 后工具输出仍被截断。P2，后续只读取 `current.batch.participants`，继续使用原批次。建议为带成员和批次过滤的查询提供窄回执。

- **候选 Run 等待的剩余输出（2026-11-07）**：Task `steam-beta-full-20261107` 在复用产品 Run `41840d218870446dba384ebd77214e58` 时，通过 `scripts/build.bat run wait -Task steam-beta-full-20261107 -RunId 6d4726de92b446519cd200994117e5ab -Seconds 60` 在原前台进程等待同快照应用全量。返回码 10 的超时快照也完整输出请求、runner 文件清单和累计阶段；原会话一次工具续接（chunk `9999c5`）被截断。持久原件见 `.build/collaboration/runs/6d4726de92b446519cd200994117e5ab.request.json`、同名 `.json` 和 `.stages.*.jsonl`。源码确认 `build_run.ps1` 的 `run wait` 有 60 秒上限且输出完整投影，与已精简的批次 `ready-and-wait` 路径不同；外层循环未丢弃中间快照，放大了读取成本。P2，候选 Run 入口的剩余缺口已确认（关联 CF-012）。继续观察原 Run，未重复提交构建或测试。后续为 Run 等待提供精简投影和不限时观察，保留原件、退出码与急件行为；未测额外耗时或 token。

- **证据读取的输出边界（2026-11-05）**：Task `lua-widget-stacks` 的 Run `7be495bde67348b5b4b7b88f10ff1d15` 精简结束回执正常；随后 Agent 自行投影整个 `evidence` 并 `ConvertTo-Json -Depth 5`，其中逐测试依赖 observation.issues 重复列出大量 `source-report-not-in-generated-project`，输出仍被截断。此处不是精简 CLI 回归失败，未确认依赖采集根因，也未估填成本。后续只投影 tests 的 test/status/seconds 和 activation 的身份字段；完整依赖证据留在不可变结果中。可考虑提供窄字段证据摘要；未为记录追加构建或复现。

- **剩余输出证据（2026-11-05）**：Task `lua-widget-stacks` 在续修 `c6fc2053fdb343579fd8efcbd627e7d8` 修订2调用 claim 时，回执仍带完整继承 testPlan、originalRequirement 和输入身份，普通工具输出发生截断。CLI 等待结束回执已精简，本证据只涉及 claim；当前用 ConvertFrom-Json 投影 id/state/editRevision/ownedFiles 避免重复读取。建议为认领回执补同类精简投影，保留完整原件；未为该反馈另开任务或执行测试。


- **发现**：同 CF-009。首批 `ready-and-wait` 返回 cancelled 后，工具输出约 1279 行、12026 个估算 token，触发截断；整份计划、输入与 19 项未运行证据占主要部分。
- **本轮修复**：CLI 的 finish/wait/ready-and-wait 默认输出精简结束回执，返回状态、计数、最多 16 个失败名称、原始结果路径与恢复入口，保留完整 JSON 原件和退出码。`-FullResult` 取得原输出，直接 PowerShell 调用保持兼容、可选 `-Compact`。回归将核对默认 CLI 路由、完整输出兼容及原证据字节未被改写。

- **排队阶段重复状态（2026-11-15）**：Task popup-new-item-animation，批次 366fdad9e1a94842b5f803d972c0035d 修订 0、Run 76ad03c1951d4eb5b80f202535bc8909。原 ready-and-wait 前台会话 14107 的单次续接（chunk 8c5c72）交替重复 Waiting for the collaboration state transaction 和同一条 Candidate slot is busy 状态。Run JSON 保留 candidate-slot 排队记录，排队后进入构建。建议按等待原因去重，仍保留真实阶段变化与急件。未重复提交或估填成本。

### CF-011 独立检查等待共享编辑屏障

- **编辑等待续证（2026-12-20）**。Task `widget-lock-menu` 的 `begin` 等待批次 `99f11f8ef79948f28a7137c4de53985d` 时返回 `A Git transaction is running; retry after its receipt is durable.`，退出码 1。同 ID 重试进入批次 `1491487c3af84e81b07a78654faab079` 修订 0，未启动独立构建。仍建议让等待中的 `begin` 在 Git 事务释放后自行续等。

- **Win10 显示桌面试验等待编辑窗口（2026-12-17）**。Task `task-7d7279fe10764e14acd0a75e122838fb` 的 `begin` 返回 `Waiting for batch 9160741f002c489095282f721f23a0b3: editing phase; editing peers task-858fce7223ae47a08a41564f2eca7f94.`。在原会话等待期间准备来宾部署和回退脚本，随后进入批次 `d159dcb4c57246dab866ee706588490d`，避开前批次仍在改动的窗口诊断文件。未为等待启动独立构建，后续沿用共同批次验证。

- **文件菜单冻结检查点提交遇到 Git 租约（2026-12-11）**。Task `task-93bf660b53e14b45b479028ef44c5ef8` 在批次 `1855e41d12354ffb9c629051f89f4e81` 修订 2、Run `6b434b59b4f449d0a20b13228fda651f` 建成并激活后，`commit` 两次返回 `A cooperating Git transaction is running. Retry; shared index was not changed.`。沿用同一认领路径和冻结检查点保存为 `ae332b785`，回执确认其他暂存项无变化。未因提交争用重报构建。

- **文件右键菜单迭代等待已封口批次（2026-12-10）**。Task `task-f1fd9a599a404ee899b49e1277cf7635` 的 `begin` 等待已封口批次 `978d980d71d6480fb7a5547203d9e3ee`。前批因需求修订变化重报计划，原前台进程在 Run `c166eac0a27247f2aba0643a0ac07e7b` 捕获输入后进入批次 `09ca2f50dd9b456fb819a1d257b08b6d`。等待期间在忽略目录准备源码和图标。检出的 `scripts/test.bat list` 报缺少启用 `BUILD_TESTING` 的生成清单，改查既有结果和 CMake 声明。未为准备改动或查询测试清单单独构建。

- **跨批次语言键阻止文档计划拆分（2026-12-09）**。Task `widget-source-switch-banner` 在批次 `1c40c1406d5240dab069955bb9728c29` 修订 0 登记 `docs/none -Independent`，轻量检查通过，仍随同行候选等待 Run `4223d22df8a341718095749468e6b1f7`。冻结时该 Task 的语言键仍待在前序批次 `4bb482453bf94a1cb26aa9378d469a43` 提交。`Get-IndependentSplitBlocker` 会因同 Task 的待提交语言键保留共同屏障，建议核对该限制能否根据当前计划的输入范围判定。本任务未为文档请求产品构建。

- **开始菜单拖入 Dock 错过共同批次（2026-12-07）**：Task `start-menu-dock-drop` 的 `begin` 返回 `Waiting for batch d41ab8c0ebe54b25a7426f6182ec56c6: editing phase; editing peers collection-last-row-title-overflow`。沿用原前台会话，在等待期间核对外部 OLE 路由和 Dock 固定流程，随后进入批次 `6a2ee9e3c4474e438454d802f3e739e3`。前批次仍持有未提交的 `src/core/dock.cpp`，本任务在现有的 Dock 拖入路由中处理落点。未为等待另行配置或编译，封口行为维持现状。

- **联合毛玻璃续修等待封闭批次（2026-12-02）**：Task `task-3fcaf2f75309417197b67efa82bcd410` 的 `begin` 返回 `Waiting for batch 650c8f82d3fd49efa16a33a4965c3e1e: editing phase; editing peers collection-widget-storage-dec02.`。源码确认协议 v4 已封闭成员，先在任务忽略目录准备补丁并核对合成 API，原等待进程随后进入批次 `bd07227421644e79825e2c76773f380c`。本任务的 `scripts/test.bat list` 同样提示检出缺少 `BUILD_TESTING` 清单，改用既有回执与 CMake 声明确认测试。沿用共同批次完成后续验证，未为等待或清单另行配置、编译或重复提交。

- **宿主预检包含仍在编辑的同行路径（2026-11-20）**：Task `statusbar-metric-reorder`、批次 `291917aceadd426ebfb021a72d04440b` 修订 0 的 `ready-and-wait` 在轻量检查 `900c47332e4b4569b09ba6697fecd33d` 报 `widgets/snowdesktop-lua-widget/library/snowdesktop-v2.lua:3015: new blank line at EOF.`。本任务两处认领路径的 `git diff --check` 已通过，同批 Lua 文件仍在编辑。首次失败未启动 Run，保留原批次等待路径修正。后续可评估就绪时先检查各自认领路径，再在共同冻结时检查完整差异。

- **宿主局部改动错过共同批次（2026-11-19）**：Task `statusbar-fullscreen-reveal` 的 `begin` 返回 `Waiting for batch 7cf8d6d16e3240e29b6bee9d8896ee3f: editing phase; editing peers version-compile-scope.`。源码与状态确认，先就绪的成员封闭了批次，状态栏路径与已有成员声明的写入范围分离，仍须等 Run `6f3c12a43971472391d0240801254b26` 捕获后才能进入批次 `5094c9fa1bef4af39f4017281d863dc3`。沿用原等待进程，另行编译的成本未测。P2，后续可评估在冻结前允许依赖范围明确、写入无冲突的新成员加入。同任务的 `scripts/test.bat list` 因检出缺少启用 `BUILD_TESTING` 的生成清单返回 1，改查 CMake 声明确认 `foreground_fullscreen`，未为查询配置。可评估缺少清单时提供声明级查询。

- 2026-11-20，任务 `foreground-motion-20261120`、批次 `77a4edee2bfc4cd8a696772aee395136` 的 `scripts/test.bat list` 同样返回 1，提示 `The checkout has no generated test inventory with BUILD_TESTING enabled.`。已从 `cmake/testing/Tests.cmake` 核对宿主调度与交互用例名，未为枚举单独配置；上项声明级查询仍可减少这次人工查阅。

- 2026-11-23，任务 `popup-dock-promotion-coalesce-20261123`、批次 `68755c88b78648ac822656a29fbd2cdc` 的 `scripts/test.bat list` 仍报告 `The checkout has no generated test inventory with BUILD_TESTING enabled.`。本次用已有通过回执与 CMake 声明确认 Dock 和拖放用例，再交同一批候选验证，未为查询额外配置。声明级查询仍待处理。

- 2026-11-30，任务 `dock-local-hover-wave` 的 `scripts/test.bat list` 仍缺少启用 `BUILD_TESTING` 的生成清单。本次从 CMake 声明和既有回执核对 `behavior_dock`、`behavior_dock-overflow`，未为查询另行配置。

- 2026-12-02，任务 `dock-first-cross-section-drop` 的 `scripts/test.bat list` 在缺少生成清单时已输出 `cmake/testing/Tests.cmake` 的测试声明，同时提示标签与实际可用性需由 CTest 确认。已据此选择 Dock 和拖放检查，未为枚举另行配置。声明级枚举在此环境可用。

- 2026-12-09，Task `status-bell-align` 的 `scripts/test.bat list` 提示 `The checkout has no generated test inventory with BUILD_TESTING enabled.`，未返回声明级清单。已核对 CMake 和状态栏预览入口，定位现有像素对齐检查，未为查询配置或编译。缺少生成清单时的声明回退仍需核对触发条件。
- 2026-12-17，Task `win10-steam-trial-1217`、批次 `10c0c3f95dc346f5975e755d772183d3` 运行 `scripts/test.bat list` 提示 `The checkout has no generated test inventory with BUILD_TESTING enabled.`。筛选可见 Dock 条目，启动和恢复条目另查同链路批次 `d159dcb4c57246dab866ee706588490d` 的冻结计划，未为查询另起构建。待核对声明清单回退的覆盖范围。
- 2026-12-22，Task `task-3a3cafe412be442ba9f49d273ac125a3`、批次 `6e7243c9042c47d3885e2fc21664e579` 的 `scripts/test.bat list` 提示 `Test inventory unavailable: The checkout has no generated test inventory with BUILD_TESTING enabled.`。已从共同候选输出的 `CTestTestfile.cmake` 和 `cmake/testing/Tests.cmake` 核对四项层级相关测试，未另行配置。待检查主检出缺少生成清单时的声明回退提示和候选清单发现逻辑。

- **工具检查晚于产品同行就绪（2026-11-19）**：Task `task-28099fa5e95f43ada8803915dff41370` 在批次 `a7803f4dc2394a50832f7057081330f3` 修订 0 申报 `tool/none -Independent`。候选路径 CLI 与看板日志夹具已通过，另一成员已 `finished`，因此 `ready-and-wait` 按已有行为进入 Run `5228547cd7684d9eaddc9ffd40a80297` 的共享等待。冻结计划只执行另一成员的产品构建和测试，工具计划未添加构建或 CTest。新 Run 的 `pathProjection` 已经由新版看板用真实记录核对。工具按冻结检查点提交为 `32c7b9b5`。后续仍可让已通过自身检查的空计划独立归档，同时保留产品成员的同一 Run。

- **同行已就绪时文档仍进入共享构建（2026-11-18）**：Task `task-52a0430b03e04412805a1170dfe1fa6a` 在绘制拆分 Run `7c5575df6d844771abc5af4a8ace0132` 通过后，只认领 `CODE_HEALTH.md`，批次 `1505fb5e92a1467b9c5865ff51cf0635` 修订 0 声明 `docs/none -Independent`。冻结计划的两方输入与认领路径无交集，回执仍随布局转场 Run `a2512aaf58bc43c4bab491588fcca955` 发布，独立回执字段为空。本轮沿用原等待会话和两次既有构建结果。源码确认 `build_manager.ps1` 仅在仍有成员处于 editing 时尝试独立发布。下一步让已通过轻量检查且输入无交集的空计划也能独立闭合，保留原构建与测试计划。

- **验证回填在登记时遇到独占租约（2026-11-18）**：Task `code-health-5` 已完成标准 Release 和原定回归，来源批次 `27ef9727dade4e739c4d0e62f2770227` 修订 0、Run `341657452b4841f2a3ee2a8a4359453b`。只为回填总表调用 `begin` 时返回 `A standalone shared-output entry owns build.lock. No editor registered; read status and retry after execution finishes.`；`status code-health-5 -Compact` 显示无活动批次或候选，无法由回执定位持有人。源码确认无编辑窗口时 `begin` 在声明计划前探测 `build.lock`。再次登记成功，文档用 `docs/none -Independent`，复用原验证。P2，文档归档阶段已能分离，后续可补只读的占用归属或等待入口。未追加构建或复现。

- **非空计划冻结遇到共享租约（2026-11-15）**：Task `dock-liquid-glass-preset` 的批次 `158b9cbde5fb4b9ca6ceb0c948f73303` 修订 0 声明 `module/selected`，轻量检查通过，`ready-and-wait` 在冻结前返回 1，原文为 `Unexpected occupied build lease; inspect status without clearing registrations.`。只读状态确认本批次仍是就绪成员，无本批次 Run；执行租约归批次 `52ec2edf1f404ddf9767db3f29d482f9` 的 Run `8cbc6a26035240dfaee1ecec50caeda5`。源码确认非空计划在冻结时尝试 `build.lock`，租约已用时会结束前台等待。本次保留同批次，等待正常释放后继续，不清除登记或开启额外构建槽。下一步是在合法竞争时等待冻结租约并保留原观察进程。
- **执行槽有候选时冻结提前返回（2026-11-27）**：Task `task-de8ccad35e8842a6b5b2eafc26ccc1de`、批次 `8df73f213e574a34a7c5fa4076dfcdf1` 修订 0 的 `ready-and-wait` 再次返回 `Unexpected occupied build lease; inspect status without clearing registrations.`，退出码 1。只读回执确认本次轻量检查通过、无本批次 Run，并列出正在构建的候选 `c9f83276237947acb1ec456d0840cd97`、Run `4ee6daa7760549b4b8123e961a13231c`。用户此时调整范围，同一编辑批次重开修订 1，旧方案未构建。合法竞争时继续等待冻结租约的处理仍待实现。
- **状态未列出候选的冻结退出（2026-12-05）**：Task `task-7cdf00a7537c4f0281dd1d19941bb26f`、批次 `b3ad8236b8d04afba3d779bde84dadea` 修订 0 的 `ready-and-wait` 返回 1，原文为 `Unexpected occupied build lease; inspect status without clearing registrations.`。`status` 显示轻量检查通过、当前成员已就绪、无本批次 Run 且无活动候选，未能确认租约持有人。保留原登记，在同批次重开记录证据并继续原构建范围。此次失败没有启动构建。下一步让前台等待保留原观察进程，并提供可核对的占用来源。
- **候选已排队时 Git 事务结束前台等待（2026-11-19）**：Task `task-40977fc85edd4847b361a242933a430d` 在续修批次 `89f6725f38da4e7089d5ad6b0e8523e1` 修订 2 运行 `ready-and-wait`，先确认 Run `c2b0ea11ae3243b78a31ef0fb20efbe4` 已排队，后以退出码 1 返回 `A Git transaction is running; retry after its receipt is durable.`。通过同一批次与修订的 `wait` 取得原 Run 的编译失败回执，未重新提交。候选已排队后的前台等待仍有可复现缺口，待核对 Git 事务发生的具体阶段并沿用原观察会话。
- **测试目标生成后的续证（2026-11-28）**：Task `dock-edge-folder-layout`、批次 `5e9fe51819564a7ea5611f21dee03e16` 修订 0、Run `6b3650ea98dd4e50a1be5f49e8fac01d` 的 `ready-and-wait` 最后报告 `latest stage end test-target-build`，随后以退出码 1 返回 `A Git transaction is running; retry after its receipt is durable.`。一次 `status -Compact` 确认原 Run 已归档，随后同批 `wait` 取得 Release 激活与五项测试通过的回执。这次恢复未重交构建。后续核对从测试进入结果归档时的 Git 繁忙处理，使原等待可续到同一回执。

- **编辑入口续证（2026-12-03）**：Task `task-e6900086b1fc493296c0070d54806e2f` 的 `begin` 等待已封口的批次 `1a004c0b400148798b9c1046214db146`，遇到合作 Git 事务后以退出码 1 返回 `A Git transaction is running; retry after its receipt is durable.`。一次重试收到相同错误。后续 `begin` 观察到原批次 Run `e75fc48ccb9845f08355846073a0c88c` 排队，原批次释放编辑窗口后成功进入 `d24232994ab1498fa8f88a920f2e4f2a`。命令没有提前取得编辑权，也未提交重复构建。可以让已处于等待中的 `begin` 保留原等待期，待 Git 事务结束后继续竞争编辑窗口。

- **计划申报遇到 Git 事务（2026-12-07）**：Task `dock-builtin-widget-menu`、批次 `2af5d7b60d1140f4a45e4e801b99ba59` 修订 0 的 `plan` 连续两次以退出码 1 返回 `A Git transaction is running; retry after its receipt is durable.`，尚未启动 Run。源码确认通用 Git 租约探测只让部分等待入口在原进程中继续。保留同批次和修订，待租约释放后重报同一验证范围。P2，待评估计划申报是否能在原调用中等待短时 Git 事务并复核输入。
- **编辑入口续证（2026-12-11）**：Task `native-desktop-dock-drop-position` 等待批次 `2371b5cf9a514843aeb2daf723f37193` 时，`begin` 以退出码 1 返回 `A Git transaction is running; retry after its receipt is durable.`。沿用同一 Task 重进等待，原批次 Run `091a499338ba4586bcd68f6a5c1e1abb` 进入资源准入后取得批次 `a3f7c710b70b4ebf84496f8f3830f599` 修订 0 编辑权。未新增独立构建。

- **路径认领遇到 Git 事务（2026-12-11）**：Task `layout-save-failure-notice`、批次 `09763dd82d7e4c4daed5f3beb017f71a` 修订 0 的 `claim` 以退出码 1 返回 `A Git transaction is running; retry after its receipt is durable.`（chunk `4b554e`）。沿用同批次、修订和路径重试后取得认领。认领阶段仍需调用方重试，未重新登记或新增候选。

- **后续菜单任务的编辑和提交交接（2026-12-07）**：Task `dock-item-settings-submenus` 的 `begin` 在上一批次候选运行期间等待，随后以退出码 1 返回 `A Git transaction is running; retry after its receipt is durable.`。Task `dock-power-menu-parity` 在批次 `a3511bf6ef014c2fbcdedfe7a06e6c81` 修订 0 已通过 Release 和共同检查后，第一次 `commit` 返回 `A cooperating Git transaction is running. Retry; shared index was not changed.`，重试同原批次提交为 `92c962364`。后续任务再次 `begin` 等待批次 `1b774e33c5a84aba9b7d4019ae10fef2` 冻结后进入 `ac5db02bd0af4517957b2ff5a58667c4`。未重复提交候选。编辑等待跨 Git 事务时保留原调用的建议仍适用。

- **按依赖拆分（2026-11-08）**：Task `collab-dependency-split-20261108` 接入 `plan -Independent`。明确豁免宿主构建和测试的成员通过自身路径检查、核对实际认领后可提前归档。临时 Git 夹具验证了构建锁占用、其他成员无关空白错误、原修订提交与关闭、共同结果发布后仍能读取独立回执，以及路径重叠和未认领时继续等待。使用原批次和现有执行槽，未启动构建或测试 Run。

- **定向修复与验证（2026-11-08）**：Task `collab-priority-fixes-20261108` 在活动编辑批次中通过 `scripts/test.bat list` 读到 34 项，提示配置输入较新；主检出的 CMake 缓存、测试清单和 CTest 日志的哈希与修改时间一致。隔离夹具独占 `build.lock` 时，第4版 `docs/none` 仍归档为 `skipped/not-required`、输入稳定，未创建 Run。清单查询与空计划不再申请构建租约；依赖拆批和闭合旧登记的退役仍按原问题记录。

- **搜索验证计划（2026-11-08）**：Task `quick-search-grid-navigation` 在批次 `90e4819966cb40f28536032064ec8748` 修订 0 查询 `scripts/test.bat list`，返回码 1，原文为 `Shared output busy: batch 90e4819966cb40f28536032064ec8748 / editing / quick-search-grid-navigation:editing.`。通过 CMake 声明和现有 CTest 清单确认 `behavior_search` 后继续原批次。目录查询仍受自身编辑屏障限制，后续待分离查询与配置执行权。

- **本轮目录查询（2026-11-08）**：Task `dock-hover-expand-20261108` 在批次 `d7c34e793bd344e19c56e369c1e793a7` 修订 0 执行 `scripts/test.bat list`，返回码 1，原始回执为 `Shared output busy: batch d7c34e793bd344e19c56e369c1e793a7 / editing / dock-hover-expand-20261108:editing, minimize-scale-easing:finished.`。改查当前 CMake 登记与现有 CTest 清单，再提交原共享批次。只读目录查询仍受编辑屏障限制，未另启构建。后续仍需将已有清单查询与配置、编译执行权分开。

- **空文档批次受构建租约阻塞（2026-11-07）**：Task `geometric-icon-title-drop` 的批次 `17540adb42054997915cb0b3dae40bdc` 修订 0 声明 `docs/none`，轻量检查通过，`ready-and-wait` 随后返回码 1，原文为 `Unexpected occupied build lease; inspect status without clearing registrations.`。当时只读状态显示并行批次 `96150660c82445c883d13f4bb56edd84` 的 Run `01e1c6c6523e4aa5865f2bd47aa41f3e` 正在执行，状态回执未识别锁持有人。源码确认 `build_manager.ps1` 在判定可直接发布空计划前尝试取得 `build.lock`。并行 Run 归档后重开同一文档批次补记证据，产品构建无需重跑。下一步分离空计划发布所需的状态事务与执行租约，或在租约占用时保留前台等待。

- **测试目录查询再次受阻（2026-11-07）**：设置图标 Task `pages-header-monochrome-icon` 在批次 `46f5094bd7c24cc38e26205ff50ad871` 修订 0 执行 `scripts/test.bat list`，返回码 1，原始输出为 `Shared output busy: batch 46f5094bd7c24cc38e26205ff50ad871 / editing / task-b2f6f0cee3ba4b22be90f33da3929a7b:editing, pages-header-monochrome-icon:editing.`。改查 `cmake/testing/Tests.cmake` 确认 `behavior_manifest`，未重复配置或构建。目录查询与执行租约的分离仍待处理。

- **同一只读入口复现（2026-11-06）**：Steam 组件联机 Task `task-e8cf97d08e2c41299365e068559911c4` 在编辑批次 `5048f0139d70451f918c67b612fac1f6` 时用 `scripts/test.bat list` 查验证计划的条目，返回 `Shared output busy` 并列出自身编辑登记。改为核对 `cmake/testing/Tests.cmake` 与已有 CTest 注册。未运行重复构建，目录入口与执行租约的分离仍待处理。

- **只读目录也被执行租约挡住（2026-11-05）**：Task `lua-widget-stacks`、批次 `d6e9ae2780214cebbcb0d47f9747e7fc` 编辑期间执行 `scripts/test.bat list`，返回 `Shared output busy: batch d6e9ae2780214cebbcb0d47f9747e7fc / editing / lua-widget-stacks:editing`。此调用只为核对计划中的现有测试名，没有请求配置或编译；随后直接读取 `cmake/testing/Tests.cmake` 完成核对，未另建候选或绕过构建租约。新增影响为计划前的只读测试目录查询被自身编辑屏障拒绝；建议区分纯目录查询与实际执行入口，尚未审查或修改工具根因，不记作已解决。
- **托盘中键任务的新证据**：2026-11-05，Task `task-3ce5856630f8469dad256d8d3b1e8fde` 的 `begin` 在批次 `e2afef9c94df420f8ef49d7f07d7c445` 等待编辑者 `task-0eb0e940aaf647079b420cdf668166cf`，随后取得批次 `853bba595c0146769419350d2d9179be` 修订0；完成五个托盘源码文件后，`ready-and-wait` 又等待同批 `nonhost-coordination-scope`。全程续接原前台 session，没有重交构建或清理登记；登记时间不计作连续等待时间。共享反馈文件当时有 VPN 任务未提交内容，待其提交后才重开本修订并追加记录，保留所有既有改动。后续结果见 `.codex-probes/tray-middle-click-20261105/record.txt`；此记录不声称已解决共享屏障。
- **实测来源**：本任务批次 `8cfc68d8bb0a4d4abc9376f54213b282`，修订6于2026-11-04 16:29:22（Asia/Shanghai）就绪；16:48:56仍等待产品成员编辑，已约19分33秒，此后继续等待超过30分钟。只读聊天快照确认另一成员仍在实现，未发现失效登记。
- **影响与边界**：21项工具需求随共享屏障延后；没有测量真实编译重叠率，不推定拆批一定更快。用户选择继续原流程等待，未授权跨聊天提醒。
- **当前状态**：原共享Run `a98535f880644c2f94aadaa10c46d0ac` 因产品源码/链接失败；续修共享Run `120b0fb34113421090f97daf926ccfc0` 的标准产品构建和激活通过，后续测试编译进程中断。原产物与首次失败保留，工具检查未计通过。
- **补充证据**：`winx-start-context-menu` 的 begin 也被上述封闭窗口阻塞。Task 于08:42:45Z登记，09:31:30Z确认仍无编辑权，09:57:12Z取得批次 `c1db4f5427724197bb8daf0f87a10589` 修订0；登记起点不能当作等待起点。任务记录位于 `.codex-probes/winx-start-context-menu/collaboration-feedback.md`。真实重叠路径经用户授权交接后由独立输入分支处理；没有新开编译槽或重复构建。
- **剩余边界**：需要编译或运行测试的计划仍使用共同候选。`New-CandidateSnapshot` 捕获全树，现有测试依赖观测未证明传递输入闭合。此类计划要提前执行，需先能生成只包含闭合改动的候选并复用原槽。历史已关闭空登记的退役问题另见下条。
- **已结束登记的新证据**：批次 `b7bc697d9cb249b198b046f4a3538a92` 因已完成 Task `task-8071ca0eeffa4e399782658dd729d837` 的空文档计划仍绑定反馈文件旧摘要，拒绝冻结；`recover` 实现明确保留 finished 登记，现有入口无法只退出该闭合成员。用户明确要求当前任务直接处理后，在真实 `state.lock` 排他事务中核对 Task completed、无 ownedFiles、docs/none、无测试/执行者，仅将该成员标为 withdrawn 并保留原计划、check、Task账本及全部其他状态。忽略目录保存原件及 `closed-doc-registration-recovery.json`，不是通用恢复入口已修复。下一步提供闭合空登记的安全退役接口，避免已转移共享文档的变化阻断其他任务。

- **本次等待证据**：Task `remove-tool-tests-20261104` 的 `begin` 等待已封闭批次 `c2e847c94366496eb443eef167f37cf5`，当时编辑者为 `task-d5e30970e8544fdca7461e632368ad5b`。原生工具测试删除不需要产品编译，仍需等待编辑窗口；其两处待删测试源码也有该任务的在编修改，须等归属闭合后接手。沿用原等待 session，不创建候选或重复提交，不估填等待成本。

### CF-012 观察等待默认超时导致模型轮询

- **独立执行期间申请编辑（2026-12-14）**。Task `fan-insert-line` 执行 `scripts/build.bat begin fan-insert-line` 返回 `A standalone shared-output entry owns build.lock. No editor registered; read status and retry after execution finishes.`。查看状态后同 ID 重试进入批次 `4ed1e62d228f4ffe8b41dad89e3eeea8`，阻塞已解除。建议该入口复用独立执行结束的前台等待，减少额外状态查询。

- **先排队的候选由更新版本覆盖（2026-12-11）**。翻页按钮对齐 Task `task-a728782c99bd4e29a6bbfe26d1582c5c` 的批次 `2371b5cf9a514843aeb2daf723f37193` 修订 0、Run `091a499338ba4586bcd68f6a5c1e1abb` 先登记并报 `Candidate slot is busy; existing materialization/executor retains its files.`。稍后登记的 Run `13d67e850a5d4fb185e4072451ca3854` 先完成激活。原 Run 构建通过，激活回执为 `superseded`。核对两份快照中本任务两处文件的 SHA-256，以及正在使用的程序哈希后保存 Git。后续可评估在排队时提示已涵盖同一任务文件的激活候选。

- **用户调整排队候选的入口图标（2026-12-11）**。Task `task-c0612c111c9544d0baf919b8fa23b051` 的批次 `1fab4dc042814bdabd239a9841d6ba12` 修订 0、Run `ee8a6a71e5f64e3590a5a86bbeb04750` 仍在排队时，用户要求改用标准子菜单箭头。核对单一参与者后发出 `run cancel`，原前台会话返回 `cancelled`、`productBuild=null`。新批次 `5b47dbc411df4450885bae2198b7b92c` 承接修改。后续可评估明确标出未编译候选的修订和取消入口。

- **候选取得编译槽顺序续证（2026-12-11）**。Task `dock-start-app-storage-routing` 的批次 `3ba6901e95164b92a45b55e2dd1deb73` 修订 0、Run `41c94c1564264ce98c4e9e3bfd16aeca` 于 12:17:15（Asia/Shanghai）创建。随后创建的 Run `6ac2e6bb48634346b21d2225db094fe2` 于 12:26:15 进入请求记录。定向 `run status` 确认后者已运行，前者仍报 `Candidate slot is busy; existing materialization/executor retains its files.`。影响在进入资源队列前的候选槽竞争。保留原观察和测试范围，未取消、重提或增加构建。槽获取顺序的原因尚未确认。

- **候选取得编译槽顺序续证（2026-12-09）**。Task `widget-source-switch-banner` 的版本文案批次 `4bb482453bf94a1cb26aa9378d469a43` 先登记 Run `f50a87d54e8c44f2b4b74bc1d535db12`；用户追加同类排查后，批次 `03518b6e3a994bfab4c8a7184c640cf4` 再登记 Run `7a5109ff34c44d0386f35ec35f1a9e03`。前序占用者结束后，定向 `run status` 确认后者已进入编译、前者仍报告 `Candidate slot is busy; existing materialization/executor retains its files.`。后者随后构建并激活成功。先登记的候选还承担共享测试，保留原会话，未取消或重提候选。可在编译槽回执中说明候选取得顺序与可复用的检查。

- **续修等待回执（2026-12-05）**。游戏模式 Task `task-2ded1b50e21f49e5bdde85f83b063b85` 在批次 `e4f9cdbc57484c1c8e192d4750fa1935` 的 Run `65e9d8d968a34029a554d96853621f21` 归档 C2338 后，首次 `repair` 返回 `Repair attempt is frozen. Observe it; no edit permission granted.`。该来源尚无续修映射。一次精简状态读取显示另一个候选 `6b2368a1bb1d4f31afa986d074095582` 正在构建，随后沿同一失败来源建立续修 `f020a018d4da4d09ba7fc6e585fd82e6`。源码确认该提示也用于当前批次封口导致的拒绝。后续可在回执中列出实际阻挡批次及等待入口。未为反馈另起构建。

- **跨批次复用候选的等待限制（2026-12-03）**。Task `dock-admin-terminal-thumbnail` 核对候选 `994e83a7949d44339bae8ed153161c65` 内的 Dock 源文件与工作树哈希一致后，使用 `run wait -RunId 31a39c7d24c84d808e1ca51966f70ad1` 观察已在运行的构建。`-Seconds 0` 在 Run 仍运行时立即返回，`-Seconds 300` 被参数上限 60 拒绝，有限等待到期只返回 `terminal=false`。批次 `wait` 要求调用者属于该批次，不能观察这个未登记为成员的候选。后续可为跨批次的只读 `run wait` 提供等待至结果或需处理事件的用法，保留现有有界观察参数。

- **排队期间已有候选包含同一改动（2026-12-02）**。Task `media-idle-double-click` 的批次 `2b8f1d44d7824ba5adeba150a22a8c65` 修订 0、Run `3f4ae75fecb34650b4ae41be42b09dcd` 排队时反复记录 `Candidate slot is busy; existing materialization/executor retains its files.`。前序 Run `c1a813edcab049ce9e3786a187755e3e` 完成后，后提交的 Run `1113aaf0b8d14c7d85d951870197445a` 先完成标准 Release。本任务逐一核对该候选和已激活 Run `974b771144ca41e79b0776fcbbd878b3` 的九个改动文件哈希，复用产品和现有测试程序。原等待进程返回取消回执，`productBuild=null`、`completedCount=0`。后续可在槽占用方生成产物后提示待排队任务核对可复用的构建和测试，保留各自的输入与验证证据。本次只核对任务相关文件，未判断整树等价或查明排队顺序的原因。

- **排队候选被新需求替代（2026-12-02）**。Task `task-f9da87b6692f4b58970f56063e80ff21` 的批次 `19a17673384c43138e37c7bbff9d7790` 修订 0、Run `61d16db747a24e2597decbb75294c98e` 报 `Candidate slot is busy; existing materialization/executor retains its files.`。同一观察进程等待期间收到新的排序与范围要求。核对该 Run 仍在排队且没有产品阶段后，按所属 Task 请求取消并等到终态，回执 `productBuild=null`、`completedCount=0`。后继批次 `fa80f7f819bd41819d194a0887dab488` 合并新需求，避免旧输入先占用一次产品构建。当前流程需要分别确认排队、取消并重新登记，可补充保持原证据的仅自有排队候选修订入口。

- **大图标文案候选排队（2026-11-20）**：Task `large-icon-help-path` 的批次 `c4a3cb381983459c9fdbff318af30b72` 修订 0、Run `95d055f943c04757b323f8426ce2450e`。原 `ready-and-wait` 会话 38238 在同一排队阶段多次报告 `Candidate slot is busy; existing materialization/executor retains its files.` 和 `Waiting for the collaboration state transaction.`。继续原会话后进入执行，Release 和本地化契约测试通过。重复提示仍可按排队原因及阶段去重。

- **组件局部刷新候选续证（2026-11-20）**：Task `task-edbf89c2988e40f28ac1cdb235b8c253`、批次 `b1a733fa04d6491280d13c55e4ec35e9` 修订 0、Run `dfc45d351d544a51814850d071891989`。原 `ready-and-wait` 会话 32512 入队报 `queued; waiting for resource reason not recorded`。继续原观察，Release 和四项定向检查通过。待核对队列原因字段的发布时点。

- **组件安装批次续证（2026-11-18）**：Task `task-6d19c3ab79f94e3681f6115e6e070c7d`、批次 `0209f167b8d547709f2480e28b595ccb` 修订 0。原 `ready-and-wait` 会话 25562 的回执 `6b44c0`、`c3b2a6` 两次报告同一个编辑者 `task-52a0430b03e04412805a1170dfe1fa6a`；`7a676d`、`c42091` 只报告 `Waiting for the collaboration state transaction.`。期间续接同一观察进程，未另查状态或提交构建。后续共同 Run `7c5575df6d844771abc5af4a8ace0132` 通过 Release 和四项定向测试。建议继续按业务阶段和短时事务分别去重。

- **前台构建重复提示（2026-11-16）**：Task `dock-single-preview-anchor-20261116`、批次 `27d647c2f4494e6baf4b8888c1db0380` 修订 0、Run `4e6e544084eb4594b04bc186c82d58b0`。原 `ready-and-wait` 会话 54194 入队时显示 `resource reason not recorded`，执行时交替重复 `latest stage start compile` 与 `Waiting for the collaboration state transaction.`，见同一续接回执 `8a133f`。全程复用该观察进程。待按业务阶段和短时事务分别去重，保留实际变化。

- **候选槽排队续证（2026-11-15）**：Task `ime-search-candidate-position`、批次 `e9de509e81f74f608fe6ae5408402da5` 修订 0、Run `0c528b8495b642cbb3e8819324cd1d00` 的 `.stderr.log` 重复记录 38 条 `Candidate slot is busy; existing materialization/executor retains its files.`。只读核对了前序 Run `c4ec5646568e428581fc02f513b2b1e7` 的执行阶段，继续原 `ready-and-wait` 会话并过滤重复等待提示，原 Run 后续通过。建议仅在排队原因或阶段改变时输出一条提示，保留原有排队状态与等待证据。

- **新需求登记中断旧候选回执（2026-11-11）**：Task `task-16065c1cdd3846c4a9e782099ce5fcc3` 的 `ready-and-wait` 正在观察批次 `75bb4514cee8497f9c13a6a9603fabc9`、Run `a1e0c45a81d34bce9dc40878df1cb736` 时，收到新需求并用同 ID `begin` 取得未认领文件的批次 `1bef5f6cf6254647bb6c8d6d72520abf`。原观察结束时仅输出 `This participant has a newer active batch. Its old result cannot verify new edits; use the batch ID from the latest begin.`，未返回已经归档的编译失败，须另读原回执；`repair` 又因空的新登记被拒绝。源码分别在 `build_manager.ps1` 和 `build_protocol.ps1` 确认两处校验。已用 `recover -ConfirmStopped` 撤回自己的空登记，并从原失败建立续修 `454c6e5ccd9f493e83a1032124afc88f`；未重交原 Run。待改进：原观察应返回与原批次绑定的只读结果并明确其不适用于新修订，空的新登记应提供明确的续修合入或撤回提示。

- **观察参数误入执行（2026-11-10）**：Task `latest-build-application-tests-20261110` 在捕获 Run `4b62b5afc49a431cb5f108cc19adf0e1` 后误用 `run invoke -RunId <捕获Run>` 等待。CLI 接受了 `-RunId`，但仍走创建逻辑并提交默认 tests/list Run `2de03c8eed2c4f549fbfd38e3285d57e`，额外执行了一次 CMake 配置和清单查询（配置日志记载 17.36 秒），未执行 CTest。既有 Run 使用 `run wait`；后续可让 `invoke` 拒绝 `-RunId` 并指明观察入口，或显式支持只观察。

- **工坊候选的观察提示（2026-11-09）**：Task `task-1723f991a9ca41aab8d21d8250c7cc86`、批次 `1bdd559292384c28b727ffd28415d7b7` 修订 0、Run `71efd003773f460887cd15d19494ee1a`。原 `ready-and-wait` session `43835` 多次交替输出 `Waiting for the collaboration state transaction.` 和同一编译阶段，入队时短暂输出 `resource reason not recorded`。原 Run 通过 Release 和七项测试，全程未重交。下一步仍是按业务状态去重并核对入队原因发布时序。

- **编辑等待的重复提示（2026-11-08）**：Task `minimize-genie-perf` 在前台 `begin` session `99245` 两次收到 `Waiting for batch d7c34e793bd344e19c56e369c1e793a7: editing phase; editing peers dock-hover-expand-20261108.`，两次之间夹有 `Waiting for the collaboration state transaction.`。同一观察随后还短暂收到 Run `7e1ab48b28994011aa1e3496cbd63a7d` 的 `resource reason not recorded`。共享过渡文件确有其他任务改动，等待本身符合协议。继续原进程取得编辑批次，未重复登记或构建。下一步是按业务状态独立去重短时事务提示，并核对 Run 原因字段的发布时序。

- **执行阶段的重复提示（2026-11-07）**：Task `geometric-icon-title-drop`，批次 `dade9af1c5cb479b84e47add78d40877` 修订 0，Run `8e306b73b26f4c0290a13cd8d92247e5`。同一 `ready-and-wait` session `22245` 在执行期间两次输出 `Waiting for the collaboration state transaction.`，并在两段回执中重复显示 `latest stage start compile`。同一 Run 最终通过 Release 构建和三项测试。记录的是观察输出重复，未发现重复提交或重复执行。后续按业务阶段标识与短时事务分别去重，保留实际阶段变化和最终结果。

- **候选槽排队的重复提示（2026-11-07）**：Task `win10-opaque-context-menu`，批次 `22546c8e67de4f5f959a99765be2c60f` 修订 0，Run `d0c0f816ff0042acaca91b6579ef4621`。`ready-and-wait` 在原观察 session `35079` 多次交替输出 `Waiting for the collaboration state transaction.` 和 `Candidate slot is busy; existing materialization/executor retains its files.`，进入执行前还短暂输出 `resource reason not recorded`。排队时本机仍有 MSBuild 和 cl 运行，原 Run 随后完成构建和两项定向测试。重复提示同样出现在候选槽排队，阅读等待输出时需过滤。保留候选槽实际占用及业务阶段变化，去重事务提示，并核对排队状态切换时原因字段的发布顺序。

- **内存排队的重复提示（2026-11-07）**：Task `task-2fd4d1befda64e58b7597f3bd2f862e6`，批次 `74d958ae21bb4c94aad34b338ee16690` 修订 0，Run `0ed3218032654c6faa899a700a836731`。`ready-and-wait` 在业务条件不变时反复交替输出 `Waiting for the collaboration state transaction.` 和 `Shared project resources busy: memory-headroom; requested 18 CPU slots / 3072 MiB`。原观察 session `82513` 持续等待，未重复提交，内存满足后原 Run 构建和定向测试通过。详细证据保存在 `.codex-probes/pages-menu-icon-weight/collaboration-feedback.md`。事务提示与业务等待仍需分别去重。

- **托盘任务的观察噪音**：上述中键任务的同一 `begin` session `34855` 多次交替输出 `Waiting for the collaboration state transaction.` 和相同的 `Waiting for batch e2afef9c94df420f8ef49d7f07d7c445: editing phase; editing peers task-0eb0e940aaf647079b420cdf668166cf.`。业务等待条件未变化，原生进程仍存活；工具传输 yield 后仅续接原 session，不另起 status 或构建。后续应区分短时状态事务与业务等待去重，避免交替提示重复输出；没有为本反馈追加复现。
- **发现**：2026-11-04，用户明确要求等待不限时长，直到下一个事件。源码确认 `ready-and-wait/watch` 默认1800秒、`event-wait`及DSH消息等待默认30秒，DSH工具另声明45000毫秒外层时限；反复返回空状态会产生额外模型调用。
- **本轮修复**：通用 `ready-and-wait/finish/wait/event-wait` 和 `watch` 默认不设截止时间，显式0同义，正数保留有界等待；相同等待提示只输出一次。票据以 `deadlineUtc: null` 记录无期限，旧票据的截止时间保留。DSH `wait-messages` 默认 `waitSeconds=0`，移除工具外层固定截止，转发调用取消信号；取消仅结束观察子进程，不取消共享Run。
- **证据与边界**：已核对本机DSH的 `dsh-tool-call-timeout-policy`：未声明工具 `timeoutMs` 时不设置该层截止。进程内持续观察不调用模型；传输yield续接同一session。测试内部故障兜底仍有界。默认/0、事件到达、显式超时、取消与编辑权不变已通过既有通用/适配器驱动，实际SDK也验证工具注册后没有外层截止。真实用户Host的长期连接及重载仍需安装环境回验。

### CF-013 共享资源的键级编辑与提交粒度不闭合

- **运行区菜单译文提交争用（2026-12-22）**。Task `dock-running-open-new` 在批次 `c23a3ff5a071491e94b70af30cd001a0` 修订 0、Run `3494208373fb45b7b5723f927825503c` 通过后，`commit -ResourceRequests` 连续两次返回 `[Errno 32] Collaboration lease is occupied`，指向 `.build/collaboration/state.lock`。沿用 13 份回执（含重开后更新的简中键）重试成功，提交 `dbb46b6c5`，未重跑构建。建议对短时状态锁争用进行有界等待，再复核键归属。

- **桌面内容映射译文提交争用（2026-12-11）**。Task `dock-content-mapping-ownership`，批次 `e8fbf64c69574473831953994c436662` 修订 0，Run `2e48ac9ec4e447dd9803eee16efe044e` 已通过 Release 和定向检查。源码保存为 `fe0c2908e` 后，两次 `commit -ResourceRequests` 返回 `[Errno 32] Collaboration lease is occupied`，指向 `state.lock`。保留原批次和 13 份请求，重试后保存为 `4c00819ea`，未重跑构建。后续可复用本条的有界退避建议。

- **资源准备遇到 Git 租约（2026-12-11）**。Task `desktop-content-status-dismiss` 的续修批次 `c7fcf2ed4b2943d7afd0873157a56f3f` 修订 2，连续 `resource prepare` 在保有两份已应用回执后返回 `[Errno 32] Collaboration lease is occupied`，指向 `git.lock`。保留已应用回执，对同批剩余语言执行有界重试，无需重复登记或构建。该错误出现在准备阶段，建议为准备和应用入口统一提供保持锁顺序的有界等待。

- **三类倍率译文提交争用（2026-12-11）**。Task `animation-speed-disclosure-layout` 的批次 `4743175ceece444eae66b438aa61425f` 修订 0、Run `4d9916f5c4e448318e725e425e5da9ac` 通过 Release 和四项定向回归。源码已保存为 `dbca1063a`。测试执行期间，对 13 份逐键请求进行有界重试时多次遇到 `[Errno 32] Collaboration lease is occupied`，指向 `state.lock`。同一组请求在原 Run 完成后重试成功，译文提交为 `1ae5e9360`。保持原键归属，未为提交另开构建。

- **场景倍率译文提交争用（2026-12-11）**。Task `context-submenu-slide-down` 的 Run `cad4dadc913d4bb3bc58b07ac3e86745` 已编译并激活 Release，源码保存在 `38ab32ec4`。旧 Run 执行定向测试期间，语言编辑批次 `051b383e48ce450ba218e45e2749fe50` 修订 0 对 26 份已应用的请求调用 `commit -ResourceRequests`，多次返回 `[Errno 32] Collaboration lease is occupied`，指向 `state.lock`。工作区的 13 个语言目录已用现成的本地化契约可执行文件检查通过。保留原回执，按同一命令有界重试后保存为 `9c8641f5a`，未为提交启动构建。

- **重开后叠加认领的续证（2026-12-10）**。Task `settings-diagnostics-export` 在批次 `8bcd9e497cd64de28da5897d9317094e` 通过逐键事务更新 13 个语言文件。修订 1 为处理源码轻量检查重开后，`claim -Add -Files src/diagnostics/diagnostic_log_export.cpp` 因继承整目录 `lang` 认领而返回 `Uncommitted language key belongs to settings-diagnostics-export: lang/en-US.json:app.settings.about_description`。源码确认 `Assert-NoResourceCommitConflict` 按合并后的路径检查，错误未提示可用不含 `lang` 的完整源码清单替换旧认领。已用该方式恢复，保留语言回执并沿用原构建计划。后续可在错误中提示整目录认领与键级事务的区别及恢复命令。未为反馈另启构建。

- **飞书刷新译文提交续证（2026-12-09）**。Task `task-a63e26b17bdc4c2d89eee4d28589773d` 在批次 `90043a316af04801957d86ccf566471e` 修订 2、Run `cb4dd7b7534949bb88331291673086bb` 构建成功并执行定向检查期间，对十三份语言请求执行 `commit -ResourceRequests`，多次返回 `[Errno 32] Collaboration lease is occupied`，均指向 `state.lock`。源码先保存在 `d02830d8d`，原语言回执保留。等既有验证退出后用同一请求重试，未为键级提交另起构建。

- **语言键提交锁争用续证（2026-12-09）**。Task `widget-source-switch-banner` 在批次 `4bb482453bf94a1cb26aa9378d469a43` 修订 0 对同一组十三份回执执行 `commit -ResourceRequests`，收到 `[Errno 32] Collaboration lease is occupied`，路径为 `state.lock`。有界重试原请求后提交 `7a2549621`，回执确认索引其他条目与工作区语言文件均保持原样。复用原构建和本地化结果。

- **逆序提交的语言键顺序（2026-12-08）**。Task `locale-key-commit-order-20261208` 在批次 `c1f5927600794f71ad16ad1a0a509c35` 修订 0 处理发布后十份语言文件仅因排序继续显示修改的问题。临时 Git 仓用旧入口复现两任务交错写入、逆序提交后仍有排序差异。新版按已核实的工作区位置落新增键，逆序提交后与工作区逐字节一致。已有暂存差异、未归属值变化和旧键手工顺序仍按原逻辑处理。六项临时检查通过，记录在 `.codex-probes/locale-key-commit-order-20261208/results.txt`，无需宿主构建。此次覆盖后续键级提交，历史顺序差异按现有整文件规则处理。

- **组件开发 Skill 译文提交续证（2026-12-08）**。Task `task-529c7397a5e3491fa625a828bf0cce3f` 的续修 Run `a70208726ebf491a90c74ccdf4b02efe` 通过 Release 和本地化契约。源码保存为 `5cd6349e4` 后，原批次 `012d4801fc8f42e5b36edfdf05037876` 修订 0 的 `commit -ResourceRequests` 多次返回 `[Errno 32] Collaboration lease is occupied`，均指向 `state.lock`。沿用原批次、修订及十份请求，有界重试后保存为 `7fe324aa8`，未为语言提交另行构建。

- **排布模式译文提交续证（2026-12-07）**。Task `native-arrange-row-sections` 在批次 `df9d330e49e3449da43697863d08c6b9` 修订 2、Run `be6ca1a88c20426e85b08b27c56c3fbc` 通过 Release、本地化契约和设置测试。源码 `4804560dd` 保存后，原十份语言请求的 `commit -ResourceRequests` 先后遇到 `state.lock` 和 `git.lock` 的 `[Errno 32] Collaboration lease is occupied`。沿用同一冻结批次及原请求，有界重试后保存为 `713ddd0cd`，复用原构建。两种租约争用都可走同一有界重试路径，等待时释放已取得的租约。

- **原生桌面整理文案提交续证（2026-12-07）**。Task `task-693307afec0549ad914ebd182fa13c1b` 的批次 `3068ab075a374a268005286da345640b` 修订 3、Run `56e3e9a9eaec4a47bba97da35571768c` 生成并激活 Release。原十份语言回执的 `commit -ResourceRequests` 三次返回 `[Errno 32] Collaboration lease is occupied`，均指向 `state.lock`。源码提交 `e49c814d9` 已保存。用户追加高级排布后，续修批次 `120358ba5aec4a7baa1a259b9c85ebd6` 修订 7 合并二十份回执时再次收到相同错误。源码确认 `build_resource_commit.py` 的 `assert_registration` 只尝试一次状态锁。保留原回执，沿用共同验证，不为资源提交另行构建。

- **暂停桌面译文提交续证（2026-12-05）**。Task `game-mode-extreme-guard` 的批次 `dad90efb4f0a4db58ffd136b1ef10dae` 修订 0、Run `be1cc525c1b74956ac96717712be4bbc` 已完成 Release、激活及本地化契约。第一次 `commit -ResourceRequests` 返回 `[Errno 32] Collaboration lease is occupied`，指向 `.build/collaboration/state.lock`。保留原请求并重试成功保存译文为 `ab19210ed`。已通过的构建和测试直接复用，未为键级提交再编译。
  同日，游戏模式说明的批次 `23538f398ba040a7a8938d9f2e0b5d70`、Run `0f56afcb31e645789dd28420c383c7ce` 完成 Release、激活和 8 项检查。源码保存为 `76eee43e0` 后，原批次的语言键提交两次返回同一 `state.lock` 错误。因说明卡需求确实变化而开始后继批次 `952cf579ee3b4902908a9d13707aeb78` 后，沿用原批次和十份请求成功保存 `4ada9377a`，没有为语言键提交重跑验证。

- **游戏模式档位文案提交续证（2026-12-05）**。Task `game-mode-resource-tier` 的批次 `0e9b392ccf3449b181089e5362431cd1` 修订 2、Run `049af9c346ca4777a79400fb895a0fb0` 已完成 Release、激活及本地化契约。第一次 `commit -ResourceRequests` 返回 `[Errno 32] Collaboration lease is occupied`，指向 `.build/collaboration/state.lock`。先保存源码 `ed89903ab`，随后沿用该批次、修订和十份原语言请求重试，保存 40 个键为 `61747b13a`，回执确认其他暂存项保持原状。多执行了一次语言提交，沿用已通过的构建和检查。

- **退出确认文案提交续证（2026-12-03）**。Task `remove-exit-confirmation` 的批次 `67ac548d74764069967a0eca00b9fad1` 修订 0、Run `ca8a1f63924d4b699cb8eee2b6aad8a4` 完成 Release、激活与本地化契约后，源码保存为 `9337b64e7`。相同 `commit -ResourceRequests` 两次返回 `[Errno 32] Collaboration lease is occupied` 并指向 `state.lock`，当时另一共同 Run `c5fa54d586d14d5880b246acb95b4789` 正在执行。随后复用同批、原修订和十份请求保存 `494668f4f`，保留工作区原有语言文件差异并沿用产品验证结果。源码确认键级提交持有 `git.lock` 时单次尝试 `state.lock`，有界退避宜在释放 Git 租约后重试。

- **壁纸单击文案提交续证（2026-12-03）**。Task `task-99b3870097d94e86b0cf1361fcbdd2e2` 的批次 `f23cbac74c9945a1b5c4e835a81c5fd6`、修订 0、Run `6e1034b711f3420ebf3547de898fd9dd` 通过 Release 与本地化契约后，`commit -ResourceRequests` 先返回 `HEAD or staged index changed while preparing language commit`，随后返回 `[Errno 32] Collaboration lease is occupied`，路径为 `.build/collaboration/state.lock`。当时暂存区可见其他任务的组件文件。先保存源码 `19fc34383`，再用同一批次和原十份请求保存二十条语言键 `cd4fc9ad0`。两次额外提交调用延长收尾，期间复用原构建与测试结果。保留索引变化检查，键级提交可区分外部索引变化与短时协调锁争用，并为后者提供有界退避。

- **启动器文案提交续证（2026-12-02）**。Task `launcher-integrity-notice-1202` 的批次 `9a81a47ef9944a57abdce3f45deaab62`、修订 0、Run `c4fd37e852684060bde31eebf6739e65` 完成产品构建与测试后，`commit -ResourceRequests` 四次返回 `[Errno 32] Collaboration lease is occupied`，路径为 `.build/collaboration/state.lock`。同一修订保留十份请求，短时退避后成功写入 `0ca399cec`，随后保存源码 `c5b52af71`。本次未为提交重跑构建。键级提交的登记复核仍只尝试一次租约，后续可在保持锁顺序的前提下增加有界退避。

- **栏组件拖拽译文提交续证（2026-12-01）**。Task `task-f9da87b6692f4b58970f56063e80ff21` 的批次 `224badf22fa34a40919b2f7bffa754ab` 修订 6、Run `dcab90e603544f98a973b9e2783e8a1c` 已保存源码 `6d37ecd5a`。定向测试期间，两次键级提交返回 `[Errno 32] Collaboration lease is occupied`，路径为 `.build/collaboration/state.lock`。随后用户将提示键从 Ctrl 改为空格，下一编辑批次写入新的十种语言请求，未重复尝试提交过时的请求，也未为提交单独重跑构建。

- **分屏主题语言键锁续证（2026-12-01）**。Task task-09e6c9a0a4214f89b01b92e4a5382189 在批次 217ede9e413d4a3084bbcf28c9284923、Run 259495484efd49dba5602c6e7edce41b 的 Release 与本地化契约通过后，从同一冻结修订执行 commit -ResourceRequests 多次返回 [Errno 32] Collaboration lease is occupied，路径为 .build/collaboration/state.lock。先保存源码 a473cbb15，原十份请求后续同批、同修订重试成功，提交 2d32a637f。未为语言提交另跑构建。源码核对 build_resource_commit.py 对登记复核使用一次 lease(state.lock)，常规协调器 Lock-State 会等短时元数据锁。下一步在键级提交保留锁顺序并验证有界退避。

- **冻结检查点提交续证（2026-12-01）**。Task `task-ad047f6385d943b88fcf95935786ab24` 的批次 `217ede9e413d4a3084bbcf28c9284923` 修订 0、Run `259495484efd49dba5602c6e7edce41b` 已通过并激活。提交最终三种语言的退出按钮时，多次收到 `[Errno 32] Collaboration lease is occupied`，均指向 `state.lock`，期间另一共享 Run `718b1b3efd284410a69f5f67dd130a22` 在执行。该 Run 结束后，按同一冻结检查点和原请求提交成功（`dc1a4ba4`），无需重开编辑或构建。源码中 `build_resource_commit.py` 的 `assert_registration` 对状态锁只尝试一次，可以在不持有 Git 租约等待的前提下复用有界重试。

- **语言键锁续证（2026-12-01）**。Task `status-bar-two-readings` 的 Run `c169fba6c8b44fb2984617c55ca021cb` 通过本地化契约。在编译和结果归档附近经源批次及后继登记调用 `commit -ResourceRequests` 多次收到 `[Errno 32] Collaboration lease is occupied`，这次错误明确指出 `state.lock`。沿后继批次 `e4d77ab991514af598c44d891233a88d` 修订 0 按原请求有界重试，提交 `b936287a7` 保存十种语言的增删键。未启动额外构建；可在键级提交中区分或短时重试这段元数据事务。

- **大图标使用路径译文续证（2026-11-20）**：Task `large-icon-help-path` 的批次 `c4a3cb381983459c9fdbff318af30b72` 修订 0、Run `95d055f943c04757b323f8426ce2450e` 通过后，首次 `commit -ResourceRequests` 退出码为 2，返回 `[Errno 32] Wait worker lease is occupied`（`0d19da`）。内置英文提示经路径提交保存为 `ff96b6f4` 后，原十个请求重试成功，保存为 `c8982e7a`。本轮沿用原构建结果，具体占用的租约仍未识别。

- **广色域显示补偿文案续证（2026-11-19）** Task `wgc-shadow-layering` 在批次 `0a379e1719334cb19f1d00861a7f0aa5` 修订 0、Run `890dcb8903ee46f5b4153a6c1231c403` 排队期间，`commit -ResourceRequests` 返回 `[Errno 32] Wait worker lease is occupied`。原 Run 通过后沿用十份回执提交 `080f33588`，没有为提交重跑构建。错误仍未指出实际占用的租约。

- **主体阴影译文提交续证（2026-11-19）**：Task `task-d303abaaffbb4e0cafd904a0798290d0` 的批次 `8d9a5bf434c4479f9b5c61287b47f69a`、Run `fa2ed75c266c42d5bd990b035e5c7df2` 通过后，源码已保存为 `c444aa55`。`commit -ResourceRequests` 两次经冻结回执、一次经后继登记返回 `[Errno 32] Wait worker lease is occupied`。`build_resource_commit.py` 对 `git.lock` 和 `state.lock` 共用同一错误信息，原十个请求仍保留。在后继批次 `3357e7e2e83645438919afc0ecf0e303` 的计划登记成功后，原请求通过键级事务保存为 `8ff632a5`。本次未为提交失败另跑构建。

- **全局高光开关翻译提交（2026-11-19）**：Task `wcg-material-extraction` 的批次 `a7803f4dc2394a50832f7057081330f3` 修订 0、Run `5228547cd7684d9eaddc9ffd40a80297` 生成 Release 后，源码提交成功。原候选仍在测试时，`commit -ResourceRequests` 首次和同一请求重试均返回 `[Errno 32] Wait worker lease is occupied`（chunks `09a2b5`、`42a106`）。十份资源应用回执仍保留。源码上的事务会尝试取得状态锁与 Git 锁，当前错误未指明哪一个被占用。待原测试结束后沿用原十份回执提交，无需重跑构建。

- **预览退出标题提交续证（2026-11-17）**：Task `folder-preview-in-place` 的批次 `d4bce4f63c1044efafa91f6e6673d544` 修订 0、Run `313b42a7ba6d491aab7c8315665a54a8` 通过后，源码提交成功，紧接的 `commit -ResourceRequests` 返回 `[Errno 32] Wait worker lease is occupied`。同一批资源请求重试成功并生成 `3940e1bc1`，额外产生一次 CLI 调用，未重跑构建或测试。等待结束回执与观察者租约释放的顺序仍待核对。

- **目录双击设置提交续证（2026-11-17）**：Task `folder-preview-in-place` 的批次 `b9f37841b0b04386b6544ce84b38e43c` 修订 0、Run `b7f4de7f803247a18a5d08058493387e` 通过后，首次 `commit -ResourceRequests` 返回 `[Errno 32] Wait worker lease is occupied`。使用同一组请求重试成功，提交 `78cdcadab`，保存十种语言的三项键变更。观察 worker 释放租约的时序仍待处理；此次未额外构建或复现。

- **撤回语言键变更的续证（2026-11-24）**：Task `nav-hint-copy` 按用户补充调整范围，取消批次 `e7180362cb0f41a0ba23175bb2e9c728` 的 Run `eebbd113646347f5bffbf5946e701233`。在批次 `f44dd6e2b9124741aae3b6401d7ca113` 通过 `resource prepare/apply` 恢复原值后，键账本已清空该 Task 的归属，但十个语言文件的 `quickNav.search.scopedHint` 被补回文件末尾。额外认领 `lang` 并恢复原位置后，`git diff --exit-code -- lang` 通过。键级回退可考虑在校验原位置对应的相邻键后恢复顺序，避免额外取得整目录归属；本次未为反馈额外构建。

- **删除键的续证（2026-11-10）**：Task `task-e8cf5ce885b04bada68577e1cb187fff` 在批次 `fb53e9157ddd4a0b95948a79dec2cc1f` 删除前台应用菜单的两项文案。十个工作区语言文件均已有无关键的顺序差异。源码确认 `resource apply` 原来要求字符串补丁，整路径提交会带上其他差异。本轮让已准备的键接受 `null` 删除，并沿用原事务和精确键提交，保留其他工作区内容。

- **工坊语言键实际提交（2026-11-09）**：Task `task-1723f991a9ca41aab8d21d8250c7cc86` 的批次 `1bdd559292384c28b727ffd28415d7b7` 修订 0 通过验证后，首次 `commit -ResourceRequests` 返回 `[Errno 32] Wait worker lease is occupied`，同请求重试成功为 `ae59bdd0`，十个归属键保存且工作区原件保留。相邻任务先提交后，HEAD 与工作区中新增键顺序不同，产生了无语义差异的剩余 Git diff。下一步核对观察 worker 租约释放时序，并评估如何在保留其他键的前提下消除残留顺序差异。此次只追加实测记录。

- **定向修复与验证（2026-11-08）**：Task `collab-priority-fixes-20261108` 的 `commit -ResourceRequests` 可按已应用回执保存归属键。隔离 Git 仓库中两项任务修改同一语言文件，分别提交时保留其他暂存键、暂存文件和工作区内容。验证覆盖冲突、重开、冻结检查点及两处提交中断，其中回执落盘后的恢复保留随后新增的暂存项。旧回执继续使用审阅后的整文件流程。

- **同一限制的续证（2026-11-08）**：Task `dock-hover-expand-20261108` 在批次 `9bbedfb79f084b298f0640acdb43a87a` 修订 0 通过键级事务写入十种语言，每种六键。Run `35f8cc2a6425485698ba6aa471027412` 的 Release 和 `localization_contract` 通过。源码核对确认冻结后的提交仍只接受整路径归属。对照 HEAD 确认每份文件仅含本任务六键后，在批次 `f833b48c9f43470693e9167a45ea1e0e` 补认领并保存，复用已验证的产品输入。额外批次用于归属补录，键级提交仍待实现。

- **通过验证后的归属补录（2026-11-06）**：Steam 组件联机 Task `task-e8cf97d08e2c41299365e068559911c4` 的十份语言键级事务通过产品 Run `1f09dda6e3014a109f4f87fc21b6f16f` 和 `localization_contract`，但 `Invoke-OwnedCommit` 仍仅检查 `ownedFiles`。本轮对照 HEAD 确认每份目录只有本任务新增的两个键，随后在 `0c2db860530548539070dc84d9a0f75b` 显式补认领并合并保存。已验证的产品输入未改动，本次仅补归属和记录，不重编、不重测。键级提交仍待实现。

- **资源请求与认领脱节的新证据（2026-11-05）**：Task `lua-widget-stacks` 在批次 `d6e9ae2780214cebbcb0d47f9747e7fc` 通过十次 `resource prepare/apply` 更新三项提示键；标准 Release 与五项回归通过后，明确路径 `commit` 返回 `Unclaimed commit path: lang/de-DE.json`。源码确认提交只看 `ownedFiles`，`claim` 又只接受 editing 状态。先按原批次提交已认领源码为 `363bea07`，保留语言改动；随后用户新增预览需求，沿用新批次 `6a3e1f0c91e7417e95bb63bf30a4c03f` 审查并显式认领这十个语言文件（仅本任务三键改动），将共同保存。后续产品构建由真实预览源码变化触发，不为补认领重编；本记录不是协作接口已修复的证据。
- **来源与确认**：2026-11-04，用户授权 `winx-start-context-menu` 交接反馈。该任务通过 `resource prepare/apply` 向十种语言各添加19个 `winx.*` 键，同文件还有 `fav-nav-bar` 的8个收藏栏键。资源事务按键安全合并，`Invoke-OwnedCommit/commit --only` 仍按整路径提交和授权，无法直接满足不混入其他任务修改的要求。
- **实际绕行**：用户仅为该次操作特许在Git协作锁下用临时索引按19键提交，提交 `3a7bb60595a7fdaf32b5bd4abc139d07d5164250`。已读 `.codex-probes/winx-start-context-menu/locale-commit.json`：记录十种语言、每语言19键、resourceRequests、`otherIndexEntriesUnchanged=true` 和 `workingFilesUnchanged=true`。临时脚本不入库，不作为通用接口已修复的证据。
- **影响与下一步**：共享资源能编辑却不能精确提交，增加例外操作和交接成本。让requestId/键级归属贯穿认领、就绪、提交和关闭，在单一Git租约下构造事务提交；覆盖已有暂存、键冲突、HEAD变化和中断恢复。当前仅登记，尚未实现，未为反馈增加构建。

- **控制目录条目的续证（2026-11-27）**：Task `task-e1342d88d140425e8982d15edc760f8f` 与 `dock-free-order-separators` 分别需要更新 `src/settings/control_settings_guidance.h` 中不同的字段。批次 `ee3c330d9bbe40f6b360cdcf62d0d7d0` 的 `claim` 先返回 `Active file edit conflicts`，前序就绪后又返回 `Newly claimed paths already have changes`。续修 Run `f6df782874c04a15b06b511ac0003ffe` 的产品和七项检查通过，前序文件提交 `61f414b21` 后才认领并在批次 `14469975a1954577920480c7602bb913` 补两条英文说明。界面语言使用现有键级事务一次合入。当前按路径保护 C++ 内容，额外候选只覆盖控制目录变化。后续可评估是否将可独立验证的目录说明按字段拆分，避免放宽一般源码的归属边界。

- **键级提交争用（2026-12-03）**。Task `collection-renderer-menu-visibility-dec02` 在批次 `f1cd94dc867447199bf78764ff813c47` 的十语言提交首次返回 `[Errno 32] Collaboration lease is occupied: ...state.lock`。重试原命令完成提交 `c3ed6b42d`，保留其他键。可将该已知短时争用接入前台提交的租约等待。

- **语言键提交续证（2026-12-15）**。Task `thermal-card` 在批次 `f01b70748e584909bb345757421190b8` 修订 0 提交 13 种语言的 26 个请求时，首次 `commit -ResourceRequests` 返回 `[Errno 32] Collaboration lease is occupied: 'D:\Code\Other\SnowDesktop\.build\collaboration\state.lock'` 并退出 2。原命令重试成功，提交 `627b78d13`。建议键级提交对短时状态租约争用自动等待，仍保留原键摘要校验。

- **语言键提交续证（2026-12-18）**。Task `pdb-failure-detail` 批次 `37058f7dac0d40d182b7c5bf8224cf42` 的 Run `b7976b4d275d4eedb8dce39fb1235bf1` 通过后，首次 `commit -ResourceRequests` 返回 `[Errno 32] Collaboration lease is occupied: 'D:\Code\Other\SnowDesktop\.build\collaboration\state.lock'`。同一组 13 个回执重试成功，提交 `c04002935`。仍建议短时争用自动等待并重新校验键摘要。

- **语言键提交续证（2026-12-26）**。Task `folder-token-polish` 批次 `560afaeb1a5446299efba7ed4fecce89` 的 Run `ee0585ebd50841728e91a7d6e192d82d` 通过后，13 个有效回执执行 `commit -ResourceRequests` 多次返回 `[Errno 32] Collaboration lease is occupied`（state.lock）。等待后原请求成功提交 `1d9f74975`。建议短时争用时等待并重验回执。

### CF-014 候选环境失配没有字段差异

- **反馈来源**：`fav-nav-bar` 事件1065（2026-11-04T11:36:20Z）。原产品成功后，候选 `b0578947517d459c8859dc0dc1018b19` 的补验Run `6834bb89369943c3b162a4027e8e47fd` 返回 `Candidate observed tools/environment changed; capture a new context`，未开始编译；反馈称回执没有列出精确变化字段。
- **影响与边界**：需要额外读取记录判断环境变化，增加恢复成本；当前按反馈登记，尚未核实具体差异和触发输入。标准产品成功、中断与补验拒绝分别保留，不放松环境校验。
- **下一步**：核对原观测记录，在有界回执中给出变化字段及旧/新摘要，保留完整记录路径；不为收录反馈重跑构建或打印全量环境。该诊断改进尚未实现。
- **只读等待续证（2026-11-16）**：Task `dock-thumbnail-hover-delay` 通过 `scripts/build.bat wait` 观察前序批次 `cb8e98ab754e46d1bd8e7c029dd0a583` 修订 2、Run `0b81da26d37f4c9f8a538e380b977882`。观察进程沿用默认工具集，候选产品日志记录 `19.50.35740.0`。等待结束返回 `Candidate observed environment/tools changed.`，须另读原批次 JSON 才取得已归档的通过结果。后续可在保留环境复验的同时输出归档结果路径、观察方的核对状态及差异字段。本次复用原结果，未重交运行。
- **应用全量续证（2026-11-17）**：Task `latest-release-msix-20261117` 先以 `run start -Action tests -Mode full` 获得 Run `ba6d5004972e40709c39950722ce42e5`，原检出 CMake 缓存指向已不存在的 Visual Studio 实例版本 `18.5.11723.231`，配置失败。随后 `run start -Action candidate -Snapshot d27bd211d61047b6a7ffc3c1c4eb4c9a -CandidateAction tests -Mode full` 的 Run `9f5cff79e08f4c1a8bbe1fd5716c8304` 报 `Candidate observed tools/environment changed; capture a new context.`，两次均未执行测试。只读对照定位到两个选择器 `CMAKE_GENERATOR` 和 `CMAKE_GENERATOR_TOOLSET`。按原候选缓存恢复 `Visual Studio 18 2026` 和 `version=14.52.37025` 后，完整上下文摘要匹配，同一快照的全量执行 Run 为 `95f8e9dcb5ea4c048eb308848e0d7548`。路径由原 Run 记录保留。后续诊断可直接给出不匹配字段名和已记录选择器的恢复依据，继续保留摘要校验。

- **跨回合只读观察续证（2026-12-02）**。Task `task-1543c9122d7f49d5acf99014fd8711d7` 的原前台会话中断后，`scripts/build.bat wait` 观察批次 `49252ffdd837441eb8d6895673dfa8f7` 修订 0 时退出 2，原文为 `Candidate observed tools/environment changed; capture a new context. Changed fields: PATH, tools.`。一次 `status -Batch` 和原批次回执确认 Run `240ee718b4534e0f9ed860cc6e490e1c` 已归档通过。保留环境差异校验的同时，可在观察退出消息中提供已归档回执的路径。此次复用已有构建和三项测试。

- **冻结输入差异续证（2026-12-03）**。Task `task-7fb6239621f74139a45fbf57cf6eea5c` 的诊断批次 `5dee825680194d41a0bf6c0bc74ad6b9` 修订 0、Run `4450b734bab740caa4111090dfa3041a` 在源码捕获前返回 `Frozen batch inputs changed before source capture.`，未编译，结果引用的批次日志尚未生成。源码核对 `New-CandidateBatchCapture` 只比较整体摘要，回执未标出差异字段或路径，因此实际变化来源待确认。对照本任务两份输入后以同一 Task 续修，批次 `66be143d55e44396bfbb47e1842b2e97`、Run `daec867e253749d893a9e464afdc09d9` 构建、激活及定向检查通过。后续可在保留摘要校验时输出有界的变化字段与现有证据路径。
- **冻结输入差异续证（2026-12-05）**。Dock 预览 Task `task-97866e769e6e4118a8594a2846a748d0` 的批次 `4ede16a7053a4afeba2e697fe33cdab3`、Run `383fd8bd491e46438c04b39a78399be1` 在捕获前返回同一错误，未编译和激活。回执只保留原摘要与 HEAD `1d0866fe6`，没有实际差异路径。同时编辑的独立组件随后提交为 `58a6510b8`，证据不足以归因到其特定文件。审核 Dock 补丁后复用原计划续修至 `ab97b6568dfb4763add5b0d68b04c7fe`，保留首轮失败。

- **跨工具会话观察续证（2026-12-04）**。Task `win10-menu-black-frame` 的原 `ready-and-wait` 工具会话失效后，`scripts/build.bat wait` 观察批次 `00f77ca7e8be4f7192b2deb9e49a4b79` 修订 0，退出 1 并返回 `Candidate observed tools/environment changed; capture a new context. Changed fields: PATH, tools.`。`status -Batch` 和已归档回执确认原 Run `8a2d766fb96c4e9e931630985b836795` 构建通过。再次出现只读续等需要另查归档结果的情况，建议在该错误上附原回执路径。沿用原构建，无需重提。

- **Codex 更新后续等（2026-12-11）**。Codex Desktop 更新使 Task `task-8c234fa056e240d3a0133355d865ec65` 的原工具会话中断。`scripts/build.bat wait` 续等批次 `ab795e37c8b04578bfa8cb615bda312f` 修订 0、Run `3ac2edb9257f4b95b6db6eee617cec63`，观察到测试结束后以返回码 1 报 `Candidate observed tools/environment changed; capture a new context. Changed fields: PATH.`。另查 `status -Batch` 和原归档 `ab795e37c8b04578bfa8cb615bda312f.json`，确认该 Run 构建、激活和定向测试 3/3 已通过，原检出 EXE 的 SHA-256 与激活回执一致。本次仅复用原构建。只读续等仍需要从原归档区分观察方环境失配与执行结果，建议在失配回执中附归档状态及路径。

- **跨会话续等（2026-12-15）**。Task `thermal-card` 的前台工具连接中断后，`scripts/build.bat wait thermal-card -Batch f01b70748e584909bb345757421190b8 -Revision 0` 在原 Run `22b8cfa0dede4cdcbc28bee074981bee` 测试结束时退出 1，报告 `Candidate observed tools/environment changed; capture a new context. Changed fields: PATH.`。另查该批次归档，结果为 `passed`，激活成功，7 项测试全部通过。当前 Release EXE 的 SHA-256 与激活回执一致，已复用该结果。建议只读续等在提示环境差异时同时列出已归档的执行结果及路径。

- **更新后续等（2026-12-19，实测）**。Codex 更新中断前台会话后，Task `display-taskbar-hide-1218` 用 `scripts/build.bat wait display-taskbar-hide-1218 -Batch 3af96155eb444301a6c8874084a564be -Revision 0` 续等。原 Run `195358b149544eabad4cb5a9608d4a74` 测试结束后，观察命令退出 1 并报告 `Candidate observed tools/environment changed; capture a new context. Changed fields: PATH, tools.`。核对批次归档和产物清单，结果为 `passed`、输入稳定、激活成功，4 项测试通过，原检出 EXE 和任务栏 DLL 哈希均匹配。复用原结果，未重交构建。建议续等返回环境差异时同时给出原 Run 归档路径和结果，方便区分观察失败和构建失败。

### CF-015 模块计划无法声明临时定向验证

- **正式和临时检查无法同报（2026-11-27）**：Task `launcher-optional-missing`、批次 `1b12c09908f947d4b0787a0128b328ce` 修订 0 同时需要本地化、启动契约及隔离 Steam 目录探针。首次 `plan -Scope module -Suites selected -TemporaryVerification …` 返回 `TemporaryVerification describes the separate observation for a module plan with -Suites none.`，修正为在同一计划理由中记录临时探针，继续保留两项正式检查。未由此新增构建。临时探针暂无结构化的计划引用，后续可允许同一模块计划同时声明正式测试和独立临时观察。

- **回收站残留条目定向检查（2026-11-23）**：Task `task-0212c99954704458993d627aa509e214`、批次 `74d22d949fe64effbf3ada760c2a8824` 修订 0、Run `39140a8c11d347a78e659349e84db21b` 的标准 Release 和激活已通过。计划登记了 `-TemporaryVerification`，单独编译同一检测源码的临时程序时，`Enter-BuildEntry` 在调用编译器前返回 `Shared output busy: batch 3ed56a6376dd4a589c7d38240b62d9b3 / editing`。该程序只需在忽略目录写入临时产物，首次检查仍须等待新批次让出执行权。保留首次拒绝，复用已激活候选。待支持把无共享产物写入的临时检查随原批次调度。

- **状态栏排序配置续证（2026-11-20）**：Task `statusbar-metric-reorder`、批次 `81a988b0c92145f38e0b889aff7a0d00` 修订 0、Run `ee1a5ae299294e158f9377dd01b1490b`。产品日志记录 Release 配置 2.9 秒、生成 3.4 秒，测试日志对同一候选目录另记配置 3.1 秒、生成 2.9 秒。定向选择 `behavior_settings`，通过 Release、激活和设置存储回归。产品与测试阶段配置能否复用仍待核对，未为记录另行构建或测试。

- **三行回收槽位（2026-11-20）**：Task `member-paint-transition`、批次 `7f9eee9647c244b188a59da0fe040c2c`、Run `fe8059e4248144b9906e6183f129ec99` 的 Release 与七项正式测试已通过。临时槽位命中和 WARP 绘制探针随后等候项目执行租约，见 `.codex-probes/member-paint-transition/build-check.ps1`；当时原检出进入另一编辑批次 `ae5ad257764749bc92f85bea31043c3a`。原反馈的绑定与调度缺口仍在；未因等待重建该候选。

- **拖拽落位回执（2026-11-20）**　Task `object-drop-refactor` 的批次 `ee60f4ec424844d49647a821c8c8b9b7`、Run `9fb8a9e442f843b5b13140e7cf158f03` 完成 Release 激活及 10 项定向测试。批次外的 `.codex-probes/object-drop-refactor/build-check.ps1` 首次在编译前收到 `Shared output busy: batch b1a733fa04d6491280d13c55e4ec35e9 / editing`。探针需要链接已验证的宿主对象来检查自身 OLE 回执和分组落点，等待期间两个集成批次先后复用编译槽。取得执行权后，核对 Run `dfc45d351d544a51814850d071891989` 的测试程序哈希、后续槽的源码差异及对象时间，复用其宿主对象完成了四种 OLE 回执、分组标签落位、源图标绘制及部分回收的定向验证。后续仍需让模块计划绑定一次性验证和指定 Run 的对象。

- **组件刷新归档库续证（2026-11-18）**：Task `task-40977fc85edd4847b361a242933a430d` 的批次 `a036f2a9fe804d96880eb29a51112ea6`、Run `866b5dc7e51647c48b1f2c738b036f31` 通过后，`save-candidate.ps1` 因槽已复用拒绝全局摘要不符，原文为 `Reusable slot no longer matches the package source batch.`。读取两份不可变源码清单，差异仅为 `CODE_HEALTH.md` 和宿主 `src/app/input/app_pointer_release.cpp`。组件包库写入时间在原 Run 内，复制前后哈希和当前槽摘要相符，记录于 `.codex-probes/code-health-04-refresh/saved-candidate-binding.json`。随后取普通执行权完成 5,156 字节生产库对照。未重编产品，后续仍需让临时验证绑定候选库，减少槽复用后的人工比对。
- **组件启停归档库续证（2026-11-19）**：同一 Task 的批次 `677ef827c6134a67967da157f8c292d0`、Run `0d9e0fb525f948568eaf454e794c9ced` 的标准 Release 和激活通过，本地化测试另有失败回执。批次结束时槽已切到其他候选，临时链接所需的三个库须重新核对两份不可变源码清单、组件包库写入时间和复制前后哈希，证据见 `.codex-probes/code-health-04-refresh/saved-enablement-binding.json`。已保存基线库，复用该产品构建，后续仍需允许临时验证绑定指定的构建产物。
- **续修中的定向前端检查（2026-11-19）**：同一 Task 的续修批次 `89f6725f38da4e7089d5ad6b0e8523e1` 修订 2，尝试通过普通项目执行权运行无产物的 MSVC `/Zs` 检查。源码核对 `Enter-BuildEntry` 会拒绝任何活动编辑批次，独立等待本批退役无法在冻结前完成，`check` 仅接收内置轻量检查。已停止该等待，合并到本批正式编译检查。后续可考虑让批次声明无共享写入的临时前端命令，并明确其执行权和结束条件。

- **组件安装事务对照（2026-11-18）**：Task `task-6d19c3ab79f94e3681f6115e6e070c7d`、批次 `0209f167b8d547709f2480e28b595ccb`、Run `7c5575df6d844771abc5af4a8ace0132`。两项正式测试覆盖设置宿主与真实 ZIP 安装。批次外的目录、来源和注册表失败对照只能在完成后通过 `run-checks.ps1 -WaitForLease` 申请执行权，会话 97616 先报告 `Waiting for the project execution lease for the installation probe.`，后续用旧、新归档包库取得 1,236 字节一致的报告。标准构建和正式测试均复用，无追加产品构建；临时定向验证仍待纳入批次计划。

- **Lua 任务绑定续证（2026-11-18）**：Task `task-52a0430b03e04412805a1170dfe1fa6a` 在 Run `dd12405be44d473f8dc0f1de02c4f260` 通过后首次运行临时 Lua 探针，入口报告共享执行租约或事务占用。本地状态转空后复用候选对象，只链接并运行 18 项探针成功。计划仍无法绑定临时检查，保留首次拒绝和通过日志。

- **退出转场和布局对照（2026-11-18）**：Task `task-b840db32d64a46a59ee07001c0df18b1`、续修批次 `15b07c6e915b4527b7516aace8f95f47` 修订 1、Run `0f369eff55414328a42b9799252a1167`。临时驱动只链接已保存的前后生产对象，修正驱动的包含路径后 `run-checks.ps1` 首次重试被 `Shared output lease/transaction is busy` 拒绝。用同一前台脚本等普通执行权后，基线复现旧位置、候选八项通过。复用已构建的产品和两项正式测试。批次仍不能直接携带专用临时验证。后续首帧对照复用相同对象，首次取得工作区租约后被 `Shared project resources busy: heavy execution lane` 拒绝，释放租约并等待两类窗口后，前后几何一致。这次只链接临时驱动和现有对象。

- **组件来源归档库对照（2026-11-18）**：Task `task-8cba4c000221462ebf59fb8874728771` 的批次 `a4b6c57ee055415fbbf1a65a3140a398` 修订 0、Run `335ff4b95ddd4b91a1a98a6142c23027` 通过后，`run-checks.ps1 -Mode candidate -WaitForLease` 只需链接已保存的驱动和库，仍在其他任务编辑期间等待普通执行权。同一前台进程随后取得租约，一次链接通过，1,935 字节与基线一致。下一步是核对批次如何携带这种已声明的临时链接和执行。复用原构建和正式测试结果。

- **原生分流临时验证（2026-11-18）**：Task `code-health-2` 的批次 `4a160c99953447c0a29e4c36b6833270` 修订 0、Run `2f4a8220a8364fb6a2d8f8a3e45c5c31` 完成构建后，独立头检查和探针首次进入执行权返回 `Shared output lease/transaction is busy; no configure, build, arrangement or process action started.`。在下一可用窗口沿用相同命令，直接链接候选对象并执行成功。批次仍不能携带此临时验证，保留首次拒绝与后续成功，未重编产品或重跑正式测试。

- **共享构建后的临时链接（2026-11-18）**：Task `code-health-04-component-packages` 从批次 `79f36ec1e5384874a0596293f404c9cf` 修订 0、Run `cbdb5b6737114bf89581afae51b16498` 保存三个库，用于注册表生产入口的临时对照。首次 `run-registry-check.ps1 -Mode baseline` 拿普通 `Enter-BuildEntry` 租约时返回 `Shared output lease/transaction is busy`，尚未启动链接。已保留基线库，后续等执行窗口补验。批次计划仍无法携带任务专用的临时链接和执行，租约本身按预期生效。

- **通知计划存储续证（2026-11-18）**：Task `code-health-8`、批次 `751ee068e3fa46439d9f69e4b5d5c99b` 修订 0、Run `7595dbbf19f64fbe8ef887806b089361`。当前 CTest 清单没有通知计划存储条目。标准 Release 和部署契约 `behavior_manifest` 通过，通知计划的读写和拒绝行为由临时生产入口对照验证。产品与测试日志分别记录向同一候选目录配置，测试阶段 CMake 耗时 6.97 秒。仍待支持模块计划按需声明临时验证及核对配置复用条件。未另开任务、重复提交或扩大到全量。

- **桌面 WCG 图标选中底板续证（2026-11-17）**：Task `icon-selection-highlight-gaps`、批次 `3cda9c8e1702464ca0e0601fb236d031` 修订 0、Run `2db7d4c8173a434e93f80ae0f85802cd`。现有 CTest 无 WCG 外观场景，经 `scripts/build.bat ready-and-wait` 选 `behavior_manifest` 核对部署。产品日志第 14–15 行记录配置 3.1 秒、生成 3.0 秒，测试日志第 7–8 行对同一候选目录再次配置 3.1 秒、生成 2.7 秒。Release、激活及部署契约通过，WCG 外观待实机。继续核对产品与测试阶段共享配置的条件。

- **副屏任务栏背景绘制续证（2026-11-17）**：Task `task-3fd9c750523d4952ba3ca65c0448048e`、批次 `1635cc113f6b4f629bf39de1f7bf8ace` 修订 0、Run `198fd59be1a44b56bd5fda8d42ed6b3e` 经 `scripts/build.bat ready-and-wait` 完成。模块计划选 `behavior_manifest` 检查发行 DLL，副屏视觉单独实机验收。产品日志第 937–938 行和测试日志第 433–434 行记录同一候选的宿主链接，测试阶段也重新复制运行资源。测试配置用时 6.27 秒，目标构建总计 55.45 秒，包含必要的测试驱动构建，未单独测量宿主重链接成本。Release、激活和部署契约通过。后续核对测试阶段能否复用同一候选的宿主产物；本条只保存实际证据。

- **托盘排序续证（2026-11-16）**：Task `tray-reorder-stability`、批次 `6dfe33bba00847aba10e134233919b4f` 修订 0。现有 CTest 没有托盘排序条目，计划沿用 `behavior_manifest` 核对交付文件，状态栏和溢出菜单用现有离屏预览覆盖模型与绘制，受保护进程的身份查询使用本机样本。模块计划仍不能直接表达这一组合，沿用 CF-015 的准入限制，未为反馈重复构建。

- **工坊管理器续证（2026-11-15）**：Task `workshop-tag-shortcuts`、修复批次 `fa1f95839c044f99903102a5a345d718` 修订 2、Run `b8b86881051544b9a29db177ba726fcc`。`.log.product.log` 记录 Release 配置及生成，随后 `.log` 对同一候选目录配置测试，用时 6.53 秒，三项定向测试通过。标签同行调整只涉及独立管理器，复用此前检查结论，另做管理器定向编译和界面核对。配置复用及批次内单一生产目标声明仍待处理。

- **组件搜索输入法候选续证（2026-11-15）**：Task `ime-search-candidate-position`、批次 `e9de509e81f74f608fe6ae5408402da5` 修订 0、Run `0c528b8495b642cbb3e8819324cd1d00`。现有 CTest 没有候选窗定位场景，模块计划选择 `behavior_manifest` 核对交付产物。`.log.product.log` 和 `.log` 对同一候选目录分别配置 Release 和测试，后者记录 CMake 用时 6.10 秒，并经部署测试的目标依赖再次进入宿主处理和资源复制步骤。构建、激活、部署契约通过，输入法仍待实机。后续核对配置能否复用及哪些宿主步骤已经有效，未追加构建或测试。

- **桌面新建重命名续证（2026-11-15）**：Task `task-3ca60eff59cc451598d8ff08695e34b6`、批次 `b25dfb595ff245c28177e87a6d7fa28c` 修订 0、Run `c6a02c5ef3ec4fb1a9d0742f2a24deac`。`ready-and-wait` 的产品日志和测试日志在同一候选目录分别记录 Release 配置和测试配置，两次日志各记 2.4 秒。原生 Windows 新建菜单回调探针独立保留，正式批次的 4 项定向检查均通过。后续核对产品配置能否供测试阶段复用。本条仅记录实际执行，无追加构建。

- **右侧时钟日历布局的续证（2026-11-13）**：Task `calendar-right-vertical` 在批次 `02eeaaccbf7a4b659193011deec3f3ed` 修订 0 经 `scripts/build.bat ready-and-wait` 执行 Run `5500c3fa9d524b258fbd749ca80cd2eb`。日历布局由现有 `scripts/preview.bat native -Component calendar-panel` 离屏入口检查，模块计划选择 `behavior_manifest` 核对交付产物。两份日志 `.log.product.log` 和 `.log` 分别记录产品和测试阶段对同一候选目录进行 CMake 配置，测试阶段配置耗时 5.09 秒。Release、部署契约及日历预览均通过。模块计划的临时验证准入和产品阶段配置复用仍待处理，未为反馈增加构建或测试。

- **托盘悬浮的新证据**：2026-11-13，Task `tray-menu-hover-popup`、批次 `ca35a82e6c8c4897bbf6ee40d9aed819` 修订 0。核对 `cmake/testing/Tests.cmake` 未发现托盘悬浮回调或应用弹窗条目，`New-TaskPlan` 仍拒绝以 `module/none` 声明仅构建的模块计划。沿用 `behavior_manifest` 核对运行产物，原场景单独保留实机验收，未重复提交已知会拒绝的计划。模块计划准入限制仍待处理。

- **日历日程间距的续证（2026-11-10）**：Task `statusbar-calendar-agenda-spacing-20261110` 通过 `scripts/build.bat ready-and-wait` 执行批次 `2a18c215bac54fd8808719e0d00aff72` 修订 0、Run `9e828f4c005c4e79986e3d9ccf5781db`。正式 CTest 未登记原生日历间距场景，计划选择 `behavior_manifest` 核对交付产物，日历间距和滚动由 `scripts/preview.bat native -Component calendar-panel` 验证。该批次的 `.log.product.log` 与 `.log` 分别记录 `Configuring CMake (Release preset)` 和 `Configuring tests`，指向同一候选编译目录，测试阶段配置耗时 5.96 秒。Release、部署契约和日历预览均通过。第二次配置能否复用产品阶段结果待核实，未为反馈再启动构建或测试。

- **状态栏间距的新证据**：2026-11-09，Task `task-6410e174671f4c9f9abd4acce724b74f`、批次 `01855ebdc0de41f4b7bc61c89b82dd77` 修订 0。右侧日期间距已有 `scripts/preview.bat native -Component status-bar` 的生产渲染和窄栏检查，正式 CTest 无对应条目。按 `New-TaskPlan` 的现有准入规则选择 `behavior_manifest` 检查交付产物，间距仍由离屏预览验证。未重复提交已知会拒绝的 `module/none`，未为反馈新增构建或测试。
- **托盘中键的新证据与处理**：Task `task-3ce5856630f8469dad256d8d3b1e8fde`、批次 `853bba595c0146769419350d2d9179be`，现有 CTest 无托盘回调条目，仍按已确认限制选 `behavior_manifest` 核对运行文件；实际中键消息生成和旧版/v3/v4 封装由忽略任务目录中的临时消息窗口驱动验证。临时项已记录所属任务、生产输入、最小范围和结束条件，不新增永久测试或全量需求；实际结果和第三方应用待验边界另记任务记录。此计划准入限制尚未修改。
- **VPN 修复的新证据与处理**：2026-11-05，Task `vpn-connect-saved-credentials-20261105`、批次 `e2afef9c94df420f8ef49d7f07d7c445` 修订0。VPN 私有后端仅有宿主消费者，当前正式 CTest 没有 VPN 条目；本任务需要复用生产后端做临时拨号参数检查及真实分流测试连接验证。依据已确认的准入限制，不重复提交已知会拒绝的 `module/none`，计划选择 `behavior_manifest` 核对交付产物，VPN 行为由忽略任务目录中的临时驱动另验。该正式条目只验证部署契约，不能作为 VPN 已验证的证据；不新增永久测试、不展开全量，临时编译仍经标准执行租约。执行结果随本任务记录保存；模块临时验证入口仍待统一。
- **编译前检查入口的新证据**：Task `winx-start-context-menu`、批次 `687b59aa338844a4bd422c7f3c899789` 修订0，移除自绘 Win+X 兜底后尝试通过 `Enter-BuildEntry` 和 `RunLeasedCommand` 执行临时 `/Zs /W4 /WX` 头文件检查；因本任务仍处 editing 被拒绝，未启动编译。此为通用入口按现有协议正常拒绝，Agent 选用入口不适配，并非执行器故障；现有批次轻检查只接受 `builtin-basic`，尚无手册化的编辑期临时前端检查入口。本次不绕过租约、不反复重试，以后续标准构建覆盖消费者编译，保留该项前置检查未执行记录。建议统一临时检查与当前任务编辑许可、独立输出及执行权的衔接，避免前置检查只能延后。
- **来源与证据**：2026-11-04，Task `task-8071ca0eeffa4e399782658dd729d837`，批次 `19f0476bc15c467f97f9d12daf5d6906` 修订0。Shell 参数局部修正有临时 C++ 生产入口探针，无对应正式 CTest；`plan -Scope module -Suites none` 返回 `Explicit no-host-tests is limited to docs/component/tool and cannot be mixed with tests.`。`build_protocol.ps1` 的 `New-TaskPlan` 确认此限制。
- **影响与本次处理**：规则默认一次性验证不扩展正式测试工程，计划入口却要求模块选择正式条目。本次增加选择 `behavior_manifest` 检查产品部署契约，参数本身仍由临时探针检查；Run `2afc920a0b284917acbca709a3e597fa` 的标准产品构建、激活和该条目通过，临时探针随后通过。没有新增永久测试或全量测试，额外编译与等待成本未单独测量。记录位于 `.codex-probes/powerrename-background/`。
- **下一步**：允许模块声明“产品构建加临时定向验证”及可审查的正式测试豁免理由，继续绑定源码、执行权、命令和结果，避免为满足计划准入选择间接条目或新增永久测试。当前只登记，未修改准入实现，也未为反馈重复构建。

- **大图标头自足性续证（2026-11-18）**：Task `code-health-20261118` 在编辑期沿用已知准入限制，先走查，再由批次 `db1f743709e343fcab58855ace19e930` / Run `672af510c8b6475a85ffb8ed27dfbe08` 编译真实消费者。Release 及 5 项定向回归通过后，忽略目录的临时 `/Zs /W4 /WX` 检查经执行租约发现 `large_icon_edit_rules.h` 缺少 `<algorithm>`（C2039，日志 `.codex-probes/code-health-20261118/compiler-probe.log`）。本任务保存该编译通过的修订并补齐直接依赖。Run `150b85cd7d3b4b9c83315a17ea29d399` 的标准 Release、设置宿主回归以及随后的独立头复验均通过。后续若能在编辑期按独立输出授权同一前端检查，可在冻结前发现这类由 PCH 掩盖的遗漏。

- **视图树预检续证（2026-11-18）**：Task `code-health-03` 在尚未加入编辑批次时，经 `Enter-BuildEntry` 请求只写 `.codex-probes/code-health-03/` 的 MSVC 预检，因批次 `27ef9727dade4e739c4d0e62f2770227` 有其他编辑任务，返回 `Shared output busy`，未启动编译。上一批提交后，独立头和编译单元检查通过。临时链接补齐依赖时又遇到事务占用，待文档批次 `6f3049166bf04f34a490dc029d28848c` 释放后复用对象，只续链接和 22 项对照。编辑期独立输出的预检入口仍待处理。

- **整树校验续证（2026-11-18）**　Task `task-8500e8ba3ef941eab3637c9875217be3` 在批次 `79f36ec1e5384874a0596293f404c9cf` 编辑期请求临时 MSVC 检查，普通入口返回 `Shared output busy`。完成走查及共享 Run `c164e4a479e344ee914b94684006e027` 后，`4a160c99953447c0a29e4c36b6833270` 也因活动编辑占用普通入口。等待释放后，无 PCH 独立前端检查及 17 项入口对照通过，复用了保存的候选对象。现有入口把独立诊断和共享输出执行一起准入，编辑期有边界的前置检查仍待处理。

- **独立动画夹具续证（2026-11-20）**：Task `task-fa8531d0618049c2844f061172e54d85`、批次 `896766e553fb40baae8e503d689e0fac` 修订 0。只改宿主私有夹具，实测由可重放计划执行。该批次的 `module/manual` 被拒为非法 suite，`module/none` 被拒为超出允许 scope。改用一项焦点隔离 CTest，复用上一候选 Run `ba0e54777f2a49619b0029ca4dea4d9c` 已完成的相关产品验证。仍待为宿主模块表达标准 Release 加已声明的独立实测。本条不增加编译或用例。

### CF-016 候选回收与人工验收登记存在竞争

- **状态栏中英切换（2026-12-23）**。用户在 `3dcd2a3ec` 交付后确认「可以了」。后继 Task `task-2bd714a1fc6846f9aaff470a8a0a022e` 对 `ime-codex-mode` 批次 `33826b5dc474447d8404ad4eb158b69d` 修订 0、Run `dd96729b285549859abf65624b6cdd35` 执行 `acceptance-record`，返回 `Saved runtime was retired by the retention policy`。登记时 Release 已由后续批次替换，用户未指明实测文件。用独立 `verify` 保存反馈，未重编。后续可按保留清单关联原改动，单独标记实测文件身份未知。

- **毛玻璃闪黑复测（2026-12-18）**。后继 Task `task-341c6e589d314e11a71ad1093a727612` 为原 Task `task-001b186d67ad48ada76fa64b3d8dce26` 的批次 `9160741f002c489095282f721f23a0b3` 修订 0、Run `42118ffb6ff14889bd0a7691639c9872` 执行 `acceptance-record -AcceptanceOutcome failed`，返回 `Saved runtime was retired by the retention policy`。外拍和日志确认跨组刷新后仍有黑底，用户安装包哈希未知。以独立 `verify` 保存实屏结论，未重编。建议支持按保留清单登记失败反馈，分别标明候选回收状态和实测文件身份。

- **托盘右键延迟（2026-12-17）**。后继 Task `task-abb05783c63b4fa3991e40a7175d8b53` 收到用户反馈问题解决，对 `trayasync1217` 批次 `4a5a95850b704acfbe3ad79f80c1a34f` 修订 0、Run `7f6df6b7dcec4862809a30a00ad9020e` 执行 `acceptance-record` 返回 `Saved runtime was retired by the retention policy`。改用独立 verify 记录反馈，不重编。后续建议允许按保留的清单登记事后反馈，并标明运行文件已回收。

- **Dock 确认窗验收（2026-12-11）**。Task `task-aa14d72dedcb4332bf6a3fe8229727dd` 的批次 `e691c58b2a69465a9de04bc9c2920360`、Run `d30ba631340a41849e181fb0ffe1b267` 通过构建、激活与 `behavior_dock`。尝试 `acceptance-start` 时运行文件已回收，返回 `Saved runtime was retired by the retention policy`。下一次活跃 Run `e3227129cb014a7dbe9b329ff03fe174` 的 Hook SHA-256 相同，主程序不同。原始探针与生产入口补测分别关联实际 Run。本任务的后续计划声明验收保留期；未为登记重编旧候选。

- **彩色 Emoji 事后复审（2026-12-09）**。用户收到 `b2c455336` 对应的实测说明后回复「没问题了，你再审阅下」，未逐项报告测试范围。后继 Task `task-5e0dfd716efc4afa851d1fea0592a84c` 先确认 Run `39373e09ffa946949da952c750d6ef1c` 已保存的主程序与激活路径 SHA-256 一致，再对批次 `abd1f70d61a84967b47ddc904bc6fcd8` 修订 2 执行 `acceptance-record`，收到 `Saved runtime was retired by the retention policy`。在任务和本条记录用户反馈。续修候选声明验收保留期，旧候选的实测反馈仍归原候选。

- **融合栏宽度快调事后复审（2026-12-08）**。用户收到 `7b15a94ac` 对应的实测说明后反馈「没问题了，你再审阅一下」。后继 Task `task-ab6feb20fe2248cd8dbd0c7229ebc312` 对批次 `a44cf64bc02540bba7d4c41e6e8e30ac` 修订 6 执行 `acceptance-record -SourceTask fusion-center-max-width`，返回 `Saved runtime was retired by the retention policy`。原 Run `a70208726ebf491a90c74ccdf4b02efe` 的清单、激活回执和下一次激活备份中的主程序 SHA-256 一致，`retention.json` 记录 `superseded-runtime`。用本次复审提交保留用户反馈与原验证结果。后续有待实测的共同计划应声明验收保留期。

- **外露托盘鼠标双击的事后验收（2026-12-06）**。用户确认 `55664f96e` 的原场景，随后报告外露触屏双击仍失效。后继 Task `task-7d171d42703743619c9a85a638f91b6f` 对批次 `a463ef514aa84a2ab9dc0dfe5edc0ad9` 修订 0 执行 `acceptance-record`，返回 `Saved runtime was retired by the retention policy`。Run `7adb1ca7c4094d77a91719affad73ba3` 的激活回执仍可查，原路径的运行文件已更新。以 `d86fd4ec2` 保存用户对鼠标入口的反馈，未重建原候选。本轮触屏与溢出面板验证计划声明候选保留期。

- **控制中心滑出期间的提示验收（2026-12-05）**。用户在收到状态栏音量图标原地点击复测步骤后回复「没问题了」。后继任务 `task-7d6a393374dc476fb612e969bf7c659f` 在登记前读得 `.build/Release/SnowDesktop.exe` 的 SHA-256 与 Run `cf4cb18024e34ea8b9181432d1854ed8` 激活回执一致。随后对原批次 `b3ad8236b8d04afba3d779bde84dadea` 修订 1 执行 `acceptance-record`，返回 `Saved runtime was retired by the retention policy`，原 Run 保留 `superseded-runtime` 回执。以 `verify` 保存用户反馈和已核对的激活身份。下一次需要实机回填的候选在原计划声明保留期。

- **显示桌面反向的分项验收（2026-12-03）**。Task `show-desktop-slow-slide-completion-dec03` 的批次 `f23cbac74c9945a1b5c4e835a81c5fd6` 修订 0、Run `6e1034b711f3420ebf3547de898fd9dd` 通过构建与六项共享检查。用户对 16:42:28 构建确认跟随最小化可原位反向，同时报告边缘提前中断和最终层级闪动。随后运行 `acceptance-record`，返回 `Saved runtime was retired by the retention policy`。用户反馈和采样保存在本任务记录及忽略目录，未为补登记重建。续修计划声明验收保留期。

- **单窗最小化复核回填（2026-12-03）**。Task `show-desktop-slide-timing-dec03` 的批次 `98d98ff30b5f43598904365d2a3a14fa` 修订 0、Run `2d75197fa2934d478bdef9c14984f775` 声明 `-AcceptanceRetentionHours 24`。滑出与首击层级回执已保存。后续共同候选换版后，单窗最小化的 `acceptance-record` 返回 `Saved runtime was retired by the retention policy`，旧 Run 的 `retention.json` 记录 `superseded-runtime`。用户反馈与本机动画日志保存在 `e449b6f12`，没有为登记重建旧候选。

- **显示桌面失败事后登记（2026-12-03）**。Task `show-desktop-slide-timing-dec03` 的批次 `c495e503e0f944978c98d833a67bbaf9` 修订 0、Run `32e334e8925c4aa98a392074a39be359` 已激活。用户确认 09:55:06 构建仍需第二次左击壁纸，Win+D 仍只有系统收起动画。调用 `acceptance-record -AcceptanceOutcome failed` 返回 `Saved runtime was retired by the retention policy`。后续激活回执的 `previousRunId` 仍对应原 Run，保留原失败证据，未为登记重建候选。本轮计划为后续用户验收声明保留期。

- **状态栏与 Dock 四项实测（2026-12-02）**。用户逐项确认 `3dfb7ee37` 的两个屏幕边缘入口、应用名前后落位、堆叠返回桌面，以及双屏高频刷新与输入操作均「没问题」。后继 Task `task-a0eeff2d534749f784db5cecefcf33a3` 对批次 `423bd582514c4e7898cb4762fbeee08d` 修订 0 执行 `acceptance-record -SourceTask task-bar-review-fixes-20261202`，返回 `Saved runtime was retired by the retention policy`。Run `0ae520d1880a4081a92531a85b424b38` 激活记录和 `superseded-runtime` 回收记录均保留。此次以 `verify` 记录用户反馈，未绑定验收 ID，也未独立测量输入延迟。原候选未重建。新落位提示候选计划保留 24 小时供实测。

- **Dock 插拔显示器实测（2026-12-02）**。用户对 `a710e79f0` 交付的原场景回复「没问题了」。后继 Task `task-28d155a253d1401fa153c539924ef95d` 对批次 `692d4099c4924975aacaa7f4ddb287d8` 修订 0 执行 `acceptance-record -SourceTask dock-hotplug-workarea`，返回 `Saved runtime was retired by the retention policy`。Run `fd9a56c609484c1ab4080d319cddf989` 的激活回执保留主程序哈希，登记时本地 Release 文件已更换。此次以 `verify` 保存用户对 Dock 位置的反馈。后续需要候选级人工验收时，可在原计划声明验收保留期。

- **事后验收回填（2026-11-23）**：Task `task-ee5042349ebc49aeb916e72a076037b1` 按用户截图对上一版加载细弧调用 `acceptance-record -SourceTask task-efa4868c9e9544fca882189ad6154b8f -Batch 4bc943e2305c4b4ca9873fd9972fa087 -Revision 0`，返回 `Saved runtime was retired by the retention policy; its manifest and validation evidence are preserved. Select a retained build or build again.`。Run `b561dd7c67564c50a3c9266a767bc1a7` 的 `retention.json` 记录 `runtimeRemoved=true`、`reason=superseded-runtime`，原计划未申请验收保留。这次回填未能登记，用户截图与原候选回执仍可追溯。B 方案的新候选申请 24 小时验收保留。后续可评估用保留的清单、激活身份及原始反馈绑定事后失败记录的条件。本次未重建旧候选。

- **无 CTest 的模块候选导出（2026-11-23）**：同 Task 的批次 `9076bbdeb07c42a0bb61705a8220e685` 修订 0、Run `6f1e5f8243f44d82bea25466f04a2b6a` 使用 `-Scope module -Suites none -TemporaryVerification … -AcceptanceRetentionHours 24`。计划通过，产品构建退出 `0`，导出报 `Invalid planned acceptance retention`，未激活。源码确认计划允许生成产品的临时验收声明，导出却拒绝全部 `none`。续修批次 `8c3a2889ae724e5c9d8a90414a8b0b15` 修订 2 将导出判据与计划对齐，沿同一槽补交付，保留首次失败回执。

- **定向修复与验证（2026-11-08）**：Task `collab-priority-fixes-20261108` 增加绑定冻结计划和产物清单的保留意图，验收开始时转为 24 小时的进行中保留。PowerShell 7 与 5.1 的隔离候选夹具走过实际验收和清理入口，覆盖登记前、登记后、其他参与者、到期、取消、运行文件修改和实际回收，回收保留原证据。升级前已冻结的运行器仍沿用其原清理策略。

- **回收发生在验收期间（2026-11-07）**：Task `task-a0a57ef0479d44e1b0732f484b0d472c`，批次 `d80a7cfd13c749c2b0a9d2402ba57138` 修订 0，Run `a6a031f21d4645f093e12fafd5c1c968`，验收 `58b3f996e74f48e4b2ae430ebfd4002b`。`acceptance-start` 已绑定保存的主程序，Win10 虚拟机部署和实测完成后，`acceptance-complete -AcceptanceOutcome passed` 返回 `Saved runtime was retired by the retention policy`。`retention.json` 记载 `runtimeRemoved=true`、`reason=superseded-runtime`，后续本机激活为 Run `cfc98b09057d46a0aaa57af82c4ae302`。此例说明成功开始的验收也会被回收打断。协调器记录以取消结束，匹配 SHA-256 的来宾实测回执和原始回收记录保存在 `.codex-probes/win10-menu-compatibility/`。后续应让进行中的验收持有有界保留租约。本次未为归档重复构建或恢复已回收目录。

- **实测来源**：Task `winx-start-context-menu` 的批次 `4badda709a8a47e48b3a0d41fb011a3b`、Run `033618dd3b8e47a9b5c002f6eadfa742` 标准产品构建、激活与5项共享检查全部通过，源码输入稳定。之后按批次/修订正确调用 `acceptance-start`，返回 `Candidate artifact runtime file changed.`。
- **已确认事实**：该 Run 的 `retention.json` 记录 `runtimeRemoved=true`、`removedUtc=2026-11-04T13:13:32.9333872Z`、`reason=superseded-runtime`；保存的 runtime 目录已不存在。另一任务的 Run `2afc920a0b284917acbca709a3e597fa` 于13:13:31Z完成新激活。原验收入口的报错来自保存运行文件验证，不能据此否定原构建、测试或推断人工验收通过。
- **影响与边界**：人工验收只能在候选全部通过后开始，登记前的自动回收窗口会使实际等待用户验证的候选无法绑定；当前活动程序也已切换为另一候选。证据为本任务忽略目录中的 `artifact-mismatch.json`、原 Run/批次结果及上述 retention 记录。没有为登记重建、补造验收结果或恢复被回收目录。
- **下一步**：在计划/就绪时允许声明待人工验收意图，按有界保留或引用租约保护该候选；验收回执区分“已被策略回收”与“运行文件被修改”，并支持在源码与运行输入可证明一致时共享后续候选。当前仅登记，不修改保留策略或验收协议，不为反馈增加构建。

- **温度卡片事后登记（2026-12-15）**。Task `thermal-card` 对批次 `f01b70748e584909bb345757421190b8` 修订 0 执行 `acceptance-record -Reporter agent`，返回 `Saved runtime was retired by the retention policy`。Run `22b8cfa0dede4cdcbc28bee074981bee` 的激活进程为 9924，打开设置时 `app.getState` 确认了该 PID。后续 Run `34d330329c314ae781c769cb01204ac9` 已将 9924 替换为 49404。保留设置窗口观察及隔离预览证据，不补造验收回执。后续计划涉及实机观察时，应提前声明候选保留期。

### CF-017 构建前缺少疑似重复构建提醒

- **Lua 堆叠续修的新证据（2026-11-05）**：Task `lua-widget-stacks` 的批次 `c6fc2053fdb343579fd8efcbd627e7d8`、Run `44d6952728834da9a562f0ca3cee0d4f` 因 `lua_script.cpp:344` 的 C2678 失败；另一参与者随后创建并冻结同源续修 `8e85d4889f2649d4bcee75036717f602`、Run `7dc1a0937f144f819730ca7217c4568e`。本任务申请 repair 时实际返回 `Repair attempt is frozen. Observe it; no edit permission granted.`；该续修中本任务为继承的 finished 成员、ownedFiles 为空，原 const 赋值尚未修正。随后用同 ID begin 取得 `7ed71775714d4abbb631f3aa02ce1786`，认领后才修改原错误。证据在各批次 product.log、repair.json 和任务修订6～7；不估填额外耗时或 token。
- **影响与处理边界**：已确认存在“失败归属尚待修改时，其他成员先冻结继承需求”的重复构建风险；本任务保留全部失败和原需求，不取消共享执行、不改冻结源码。后续应在续修冻结前核对实际失败是否已有修改或责任方仍需编辑，避免只重新登记便立即重编。此处仅追加反馈，未扩大协作设施修改或测试范围。


- **发现时间与来源**：2026-11-04，CLI / Codex。用户要求“运行全量测试，全通过后发布最新构建到 Steam 测试分支”；来源 Task `steam-beta-full-20261104`，批次 `3b076c67bf27443db7784b8cc827df2a` 修订0，Run `3e8c97aed3ec4ff1a3caeeed850c1392`。本条由用户在侧聊明确要求登记并提交，记录 Task 为 `duplicate-build-warning-feedback-20261104`。
- **已观察事实与证据**：Agent 核对干净的 `release/v1.0.14.0` 后，未先核对已有标准 Release 和测试程序能否复用，便提交 `plan ... -Scope public -Suites full,tools -Inputs version.json` 与 `ready-and-wait`；观察回执随后报告 `latest stage start configure`、`latest stage start compile`。用户指出仓库已有产物复用规则，并建议“两次源码一致发出警告”。原始请求与日志保存在 `.build/collaboration/runs/3e8c97aed3ec4ff1a3caeeed850c1392.request.json`、同名 `.json`、`.stdout.log`、`.stderr.log`，批次计划为 `.build/collaboration/3b076c67bf27443db7784b8cc827df2a.plan.json`。
- **证据边界与效率影响**：已确认执行判断遗漏了既有产物复用核对；尚未比对前后构建输入、目标和产物，也未核实实际重编单元，不能认定已经发生重复编译或估填耗时、token。缺少执行前提醒可能增加可避免的配置、构建检查与重编成本。用户要求重跑全量测试本身仍须实际执行，不能据此复用旧测试结果。
- **后续核对与用户澄清**：同日只读核对确认本轮沿用原编译目录，产品构建未实际编译 C/C++ 源文件；97项测试的目标构建实际编译39个单元，耗时346.68秒。紧邻的前一成功候选 `e8b790535ae54b9faa90c5226391c63c` 只选择 `localization_contract`，不能证明其他测试程序已最新。用户据此确认平时不构建未选择测试，本轮补齐全量所需目标是合理的；本轮不作为已确认的重复构建案例。告警建议须区分产品与所选测试目标是否齐备、有效，实际固定并行策略另见CF-018。
- **建议触发与位置**：在计划预检时给出建议，提交构建执行前重核；当前源码、构建配置和工具链身份与某个成功 Run 一致，所需目标的产物仍保留且可核对时，提示疑似重复构建，并附原 Run、产物位置和纯执行测试入口。仅源码一致或其他身份信息不全时，只提示待核对，不判定可直接复用。优先复用现有输入、成功 Run 和产物记录，不为提醒另建缓存体系。
- **建议边界**：同一构建请求只提醒一次，不在排队或状态读取时重复输出；前次失败、所需目标缺失、产物回收或输入变化应给出具体原因。提醒不自动跳过构建、不充当测试通过证据、不要求用户再次批准；Agent 继续构建时说明既有产物为何不足。只需重跑测试时引导使用匹配候选的纯执行入口，保留全部选定测试的实际执行要求。
- **优先级、状态与下一步**：P2，待核实；仅登记建议，未修改协调器或实施告警。后续核对现有构建预检和复用提示能力，确认最小接入点及可用身份字段，再按实际改动选择定向验证。本次不为反馈新增构建或测试，不操作来源 Run，不改变原全量测试与 Steam 发布任务。

### CF-018 固定内存估算限制编译并行且缺少动态调整

- **运行证据（2026-12-20）**：Task `title-weight-step`，批次 `dceee36400064572aece387f452fff52`，Run `a3a316a6dce74239a628606cccb8d7c4`。用户反馈编译慢。执行 `scripts/build.bat ready-and-wait title-weight-step -Batch dceee36400064572aece387f452fff52 -Revision 0`，产品日志记录 `heavy, 1 compiler(s), 4864 MiB assigned (within-base)`。09:11:02 UTC 资源快照显示 18 CPU 槽、已运行 1514 秒，产品日志已列出 231 条 cpp 编译记录。同批修改涉及宿主公共头，无法把耗时归因于单一文件。后续普通命令补至 7680 MiB 使用 8 路，测试重型命令补至 8192 MiB 使用 3 路。Release 已安装、8 项测试通过。建议核对首条长命令的内存准入及阶段边界，未为此重跑。

- **后序候选未显示内存等待来源（2026-12-17）**：Task `kitten-visibility` 批次 `21219a15c51440bd8e84fba738311532` 的 Run `e69139b1e5ef4987850968d31dcd477f` 显示 `memory-headroom`，冻结请求 4352 MiB，系统余量 4027 MiB，当时可用 5041 MiB。Task `kitten-wand-wheel` 批次 `65905c6ff2f24aa6abd8fe0f4ace6ba7` 的 Run `ea4721c0ad184d0c9048d8d7c2f8e07a` 仅显示 `Candidate slot is busy`，需对照两个等待进程才能定位依赖。按用户要求保留队列和运行中的虚拟机，前序 Run 随后通过，未重交。建议槽位等待摘要附上前序 Run 的准入原因及内存缺口。

- **实机验证与构建相互等待（2026-12-17）**：Task `task-4f955245d5ba4a2687c687def3c63763` 等待前序批次 `744f3c51c52a4fd1842e5425addeefbe` 提交同一启动文件。Run `873229a98a004dd6910916fdaebec452` 回执为 `Shared project resources busy: memory-headroom; requested 18 CPU slots / 3072 MiB`。宿主当时可用物理内存 5133736 KiB，验收用 Win10 虚拟机仍运行。挂起该虚拟机后原 Run 进入 running，未重交或降低准入条件。建议在等待同一路径时显示前序 Run 的资源等待原因，以便区分编辑占用和可释放的实机资源。

- **同任务修订遇到冻结申报（2026-12-09）**：Task `desktop-idle-auto-restore`、批次 `604e056f819f4685bd34f71b492cd4cb` 修订 0、Run `905bbb2e31984a24aa5405804246879f` 申请 18 CPU / 3072 MiB，系统余量要求 4027 MiB。准入回执显示队首无其他 Run 占用，曾观察到可用物理内存 6265344000 字节，原因为 `memory-headroom`。用户补充缺陷后确认只有本任务参与，Run 在资源准入前撤回，保留 `cancelled` 回执，未执行产品编译或测试。同 Task 已切到新批次，按实际宿主和定向测试需求显式申报。后续继续核对 `plan` 是否能在冻结前提示普通产品的默认最低申报与当前余量冲突。

- **冻结队列的内存申报（2026-11-10）**：Task `calendar-ics-mixed-dns-20261110` 通过 `ready-and-wait` 提交批次 `a6e4c11a3bd047aca4319cdfbbf64449` 修订 0、Run `4fbc0fe964244421b9910adcd9f373b6`。产品仅改动一个 HTTP 实现文件。默认申报 18 CPU / 8704 MiB，Run 的 `resourceAdmission` 记录系统余量 4027 MiB、排队原因 `memory-headroom`。确认仅本任务参与且尚未开始编译后执行 `run cancel`，原回执保留 `cancelled`。对该回执执行 `repair` 返回 `Repair requires a failed/invalidated/interrupted saved attempt, never a live frozen batch.`。同 Task 通过 `begin` 在批次 `ac30398eb4534399b5ad96f79d9c910d` 修订 0 重新认领，按 2 CPU / 2048 MiB 申报。命令边界的动态并发尚未运行，冻结队列仍须通过初始预算准入。后续评估排队前能否依据实际变更预估更低预算，或明确文档化取消后重开流程。未为记录另启构建，额外耗时未单独测量。

- **发现时间与来源**：2026-11-04，CLI / Codex；来源 Task、批次、Run 同CF-017，记录 Task `adaptive-build-parallelism-feedback-20261104`。用户在了解本轮资源配置后指出内存计算过于保守，并要求登记动态并行建议；与CF-009的小范围工具默认申报问题分别跟踪。
- **源码确认**：`scripts/build_entry.ps1` 的 `Get-CompileResourceJobs` 统一使用 `min(cpuSlots, max(1, floor((memoryMiB - 1024) / 2048)))`；普通测试源码、WinUI和重型模板未在此区分。`Get-DefaultResourceRequest` 根据提交时可用内存计算申报，扣除系统余量后再留25%；各构建命令从冻结预算计算并行度，未按后续可用内存动态调整。`scripts/build_telemetry.ps1` 在Visual Studio入口传入 `--parallel 1`、`UseMultiToolTask=true` 和上述 `MultiProcMaxCount`，覆盖预设项目并行及缓存中的编译默认值。
- **本轮实测**：24逻辑处理器，申报18 CPU槽、3584 MiB内存，系统余量4027 MiB；公式得到1路编译，MSBuild采集确认单节点。本轮测试目标构建346.68秒、实际编译39个单元；其中 `SnowDesktopBehaviorTests` 的5个编译单元耗时137.19秒，链接14.87秒。构建尚未结束时的进程组采样峰值为5183995904字节，约4.83 GiB，超过3.5 GiB申报；记录为 `memoryBudgetMode=advisory`，没有内存硬上限。证据为原Run请求/状态、`.stages.*.jsonl`、`.msbuild.*.jsonl`、`.resources.json`及批次 `.log`，不为反馈另跑构建。
- **影响与证据边界**：固定估算在本轮将编译额度限制为1；CPU预算较高不代表编译能使用对应并行。用户认为普通目标的每进程2 GiB估算偏保守，建议校准；现有峰值是进程组级观察，不能视为单个编译器成本，也未测得提高并行后的提速或安全上限。测试补建的必要性与调度效率分别判断，CTest执行并行不等于编译并行。
- **改进建议**：优先复用已有测量，区分普通C++、WinUI/PCH/重型模板及链接阶段，联合校准默认申报与每路内存估算，避免只调小系数而继续低报实际需求。先评估在阶段或目标边界读取可用内存、依据历史峰值调整下一条构建命令并行度；编译途中逐文件调度可后续评估，内存充足增加派发、余量下降暂停新派发，保留已完成对象并让已启动工作正常结束。
- **实施**：Task `task-d5e30970e8544fdca7461e632368ad5b`，批次 `c2e847c94366496eb443eef167f37cf5`。每条构建命令开始前按可用物理内存、其他预留及工程依赖图计算并发，普通C++按768 MiB/路，WinUI/PCH/未知图按2 GiB/路，保留1 GiB工具开销、系统余量及256 MiB转换余量。可通过原资源事务申请补充内存令牌，命令结束释放；共享模式不抢占已有排队请求。CPU上限、冻结请求、源码/输出租约和进程取消不变，决策追加到同一Run阶段记录。
- **已产生证据**：Run `b86306f47fac4ce0947ebee29497c640` 的日志实际记录 `ordinary, 4 compiler(s), 4096 MiB assigned (supplemented)`，超过初始2048 MiB申报；本次已实际走到多路派发。该旧验证为5/7通过、2项观察/JSON失败，整体未通过；后续修正了Run观察对无`name`事件的处理，并把目标额度上限扣除其他Run的占用。用户明确删除工具测试后，撤回本任务新增的测试代码及7项选择，后续不重跑、不为验证新增编译。
- **状态与边界**：P2，命令边界动态调度已实现，最终修订通过源码与语法检查，完整运行效果留待后续必要构建观察。下一个目标根据压力升降并发，保留已完成对象；已启动的MSBuild命令内不调整并发。当前估算尚未按单编译器历史峰值校准，不把原Run的进程组峰值当成每路成本，也不声称已测得产品构建提速。原始反馈和来源Run保持不变。
- **后续实测**：2026-11-07，Task `task-9987ba375c1b47cc8ec924de4e3290d3` 通过 `ready-and-wait` 等待批次 `8ca267d6e27c4db6881e0d52a221e1d9`、Run `fe0bc8b0d10341ff802925c40cc7fa9e`。产品重型命令申报 18 CPU 槽和 3072 MiB，启动时可用 8197 MiB、系统余量 4027 MiB，补到 3840 MiB 后仍为单路编译。产品阶段实测 1210.656 秒、进程组峰值 5264121856 字节，产品构建和激活成功。随后普通命令重新评估并取得 8192 MiB 与 9 路编译。证据为产品日志、`.stages.*.jsonl` 与 Run 的 `productBuild.resources`。保留本例用于评估阶段内重新分配的价值，现有记录无法推出产品阶段的安全并行上限或可节省时长。

- **桌面剪贴板快捷操作候选（2026-11-30）**：Task `clipboard-paste-file`、批次 `49c82b57f9e24db29d2f19a245db5e86` 修订 0、Run `a82fb7b4a49549089f34afad4121ded4`。`ready-and-wait` 的产品阶段申报 18 CPU 槽和 3072 MiB。`compile-scheduling` 将目标命令判为 `heavy`，按 2048 MiB/路分配 1 路编译，未补充内存。现场核对 MSBuild 为 `/p:MultiProcMaxCount=1`。该 Run 的 `.resources.json` 记录执行 832.706 秒时仍在编译，进程组峰值内存为 1392877568 字节，采样仅覆盖当时已执行部分。Release、本地激活和本地化契约测试通过。后续可核对重型目标的额度能否在普通宿主编译阶段重新评估。保留原 Run 的阶段与资源记录，无追加构建。

### CF-019 应用全量被扩大为工具回归并阻断产物打包

- **来源与已确认事实**：2026-11-04，CLI / Codex，Task `steam-beta-full-20261104`，批次 `3b076c67bf27443db7784b8cc827df2a`，Run `3e8c97aed3ec4ff1a3caeeed850c1392`。用户要求应用全量通过后发布 Steam 测试分支，Agent 错将已有 `full` 语义扩大为 `full,tools`，额外执行协作系统回归。用户指出后已撤回工具结果作为发布门槛，未修改或补验工具实现。
- **执行证据与处理**：产品标准 Release 构建通过并完成激活；根据生成的 CTest 标签声明逐项核对原始日志，应用 full 的34项均实际通过。额外工具项出现子进程超时、并行窗口及结果复用断言失败，原因尚未逐项确认。剩余工具执行已请求取消，原批次终态为 cancelled；不将其记为整批全量通过。逐项应用日志摘录及原文件 SHA-256 保存在 `.codex-probes/steam-beta-full-20261104/application-full-evidence.json`。
- **产物共享限制**：`Get-SnowDesktopPackagingContext` 要求 Run 整体 passed，不能直接使用上述产品阶段独立通过的保存产物。为沿用现有严格入口，提交相同冻结快照 `934835ff2c97416882ea674ff67b0eb5` 的仅 Release Run `e88cff3183ff43e8a56740bb2850fb9f`，复用现有编译目录且不重复应用测试。源码确认的入口限制与本次错误扩大范围分别记录，不据此放宽校验。
- **影响、边界与下一步**：P1，已确认。额外工具执行延误发布；不估填额外耗时或 token。Agent 应按现有 full 定义选择应用集合。后续如需改进工具，评估按独立产品阶段、产物身份及明确应用测试集合签发发布证据，保留工具失败和取消的原始结果；本任务只记录反馈，不扩展修复或新增编译测试。

- **后续范围收缩**：2026-11-04，用户明确要求移除现有全部工具测试，并要求后续尽量不写测试、必要时只登记临时测试。Task `remove-tool-tests-20261104` 删除工具测试源码、夹具、注册、专用聚合和预设，清理长期执行说明；保留生产工具、现有应用测试及原始失败证据。此次只做差异、脚本语法和元数据核查，不为删除工具测试重新编译或重跑旧工具集合。打包入口的产品阶段证据限制仍待后续处理。

## 有效设计与验证记录

原反馈同时确认：写入前门禁、begin/claim/plan/ready/commit 主流程、`otherIndexEntriesUnchanged`、冻结输入摘要和 `builtin-basic` 有效；持久执行失败时不静默回退的约束应保留。

- 初次实现提交：`baa7ba28`，定向工具驱动编译通过，保留“待验证”历史。当前上下文的目录写入与持久启动探测通过。
- 首轮验证批次 `b9d1339789704937b16c69e2e5d6e4ad`，Run `56d00c52202e475fa878cef1795e8ac3`，19 项中 8 项通过。`build_collaboration` 验证了通用任务连续关系、追加/替换认领、脏路径接手要求、精简状态和延后关闭后共享批次继续完成；实际 DSH SDK 检查通过。PowerShell 5.1/7 的预览空参数和引号传递通过，所在过程驱动随后因内存准入超时失败。
- 11 项失败保留在原批次日志和 coverage：多项 Run 等待内存准入；DSH 唤醒夹具缺少具体任务名、Client 显示版本未同步为独立失败。用户释放内存后，续修仅补失败项及 SDK 影响项；其他通过结果按未变化的实现与依赖引用。
- 原 DSH confined 沙箱及真实 Host 热重载仍需原环境回验。反馈收录不代表该环境已修复；执行权、消息授权和数据保护继续沿用原规则。
- 共享Run `120b0fb34113421090f97daf926ccfc0` 的标准产品构建退出0并激活 `.build/Release/SnowDesktop.exe`；批次因测试编译进程消失被显式恢复为interrupted。产品结果不作工具测试通过证据，后续只补未执行和失效检查，复用已有对象及运行文件。
- 后续批次 `8fd40d83bd8643e5849f07fcb57ad744`、Run `81878ff165874a35928e5fc45d6e0739`：25项共享检查中21项通过、4项失败；编译尝试保存为 `229167aa`。`build_collaboration`、`build_foreground_wait`、`build_run_process_lifetime` 验证了通用CLI无期限等待/显式超时、精简回执原件保持、关闭边界、Job诊断和预览argv。DSH事件夹具误调受限命令、SDK隔离配置、Shell伪CMake元数据及资源夹具热改竞态继续定向续修，不把整批记作通过。
- 批次 `31f17169553e4ad8bb280107e685fe27`、Run `9e4fd9334e0c4d8e91dce0a0d4fad684` 的资源预算检查通过（87.05秒）；保留Shell嵌套目录、DSH总时限和SDK注册失败。SDK最小探针确认新参数使用了不受支持的DSL字段，已改为已有桥接层校验。DSH原输入独立诊断118.38秒完成，说明120秒总预算余量不足；并行准备隔离根目录与驻留场景，保留原总时限，不用延长预算掩盖开销。
- 批次 `57baf8ec85bd41feabb5e91fb5079a15`、Run `0b5cd5d045f348d88a9f04b273d9babf`：真实SDK与工作流通过；DSH综合到冷会话场景仍超120秒。夹具目录时间表明前段约71秒、驻留场景约26秒后才开始冷场景；续修将Host与两个独立驻留场景重叠，仍使用最多三组及原120秒预算，单补该失败。
- 最终工具续验批次 `4badda709a8a47e48b3a0d41fb011a3b`、Run `033618dd3b8e47a9b5c002f6eadfa742`：5项共享检查全部通过、输入稳定；其中本任务仅补 `dsh_collaboration`，90.30秒通过，编译与链接无警告。改动保存为 `03c60893`；此前尝试 `229167aa`、`c0e01116`、`a9d80e2a` 的失败历史保留。
- 本任务21项工具需求均已有对应通过证据：17项引用 `81878ff165874a35928e5fc45d6e0739`，资源预算引用 `9e4fd9334e0c4d8e91dce0a0d4fad684`，工作流及实际SDK引用 `0b5cd5d045f348d88a9f04b273d9babf`，DSH综合引用最终Run。此为分批修正后的定向证据汇总，不称为单次21项全量通过。只读反馈收尾不新增构建。

### CF-020 验收产物路径拒绝缺少修正示例

- **发现时间与来源**：2026-11-05，CLI，Task `task-91fa4754b4214c029e5d1c3ca31e2330`；候选Run `4f2a90912e50419b9f43e671b909f64f`。
- **现象与证据**：Agent 在 `acceptance-start -CandidateRun` 中误用 `.build/Release/SnowDesktop.exe`，回执为 `Acceptance file is neither a saved runtime nor a present candidate input.`；改传保存runtime中的绝对路径又返回 `Unsafe candidate relative path.`。最终传 `-Files SnowDesktop.exe` 成功，验收记录 `71a637d093eb45469aed5d690a0625a9`。路径误用属于调用方；回执没有同时说明基准目录与可执行修正示例，增加了跟进读取和调用，没有引发额外产品编译。未测量额外耗时或token数量。
- **源码确认**：`build_acceptance.ps1` 的 `New-SavedRuntimeAcceptance` 先将路径解析到保存runtime，再匹配产物或原候选源码；`-CandidateRun` 不兼容 `.build/Release/` 前缀。第4版批次 `-Batch/-Revision` 的前缀兼容仍存在，原手册中的批次示例有效，不把两个入口混为同一错误。
- **处理与下一步**：已在手册明确CandidateRun运行文件采用runtime相对路径、拒绝绝对路径及Release前缀。尚未修改错误回执；后续可按入口返回 `-Files SnowDesktop.exe` 修正示例，同时保留源码输入的仓库相对语义和原安全检查。本次仅文档澄清，复用上述实际拒绝/成功与源码走查证据，不为反馈增加编译或常驻测试。

### CF-021 协作提交无法直接保存空验收记录

- **Dock 弹窗快捷键验收（2026-11-21）**：用户对 `77e3f051` 的两种原场景实测回复「没问题」。续接 Task `task-c4e4db5febf0424a92b3c2161a587db7` 核对本地 EXE 与原 Run `c5b42bd5c237467aa22e089f0b3fb47c` 激活回执的 SHA-256 一致。空验收提交入口仍缺失，本条随 `verify` 提交保存，复用原构建和测试记录。

- **Dock 实机验收续证（2026-11-20）**：Task `dock-reserve-stay-awake` 对提交 `7be96636` 的用户反馈已保存为验收 `0bd8923472de4010b071439b41426da2`，绑定批次 `f38b4e6ae1cd41a3a8b3773bee16cae0`、修订 0、Run `4b718a58576f4d2c9e91c6b635e2d766` 和本机相符的可执行文件哈希。协作提交尚无空验收入口，复用后续状态栏功能批次分路径归档验收；原候选不重建、不重复运行通过的检查。

- **状态栏动画验收续证（2026-11-20）**：同一 Task 的提交 `3a2249dc` 已通过用户实测，验收 `6b00af0eca6244e4b3352f2817cdb2a8` 绑定批次 `b95ae8b1b15c470ab133d68ea7f045b8` 和 Run `aaa80180d1684acf87ddc1ae384adb80`。用归档批次 `4fc05d805ede48d6b1159476ece55bf8` 保存验收提交，沿用原候选与三项定向测试结果。

- **首次添加授权验收（2026-11-18）**：Task `widget-add-authorization` 收到占位保留和授权后原位加载的实测反馈，验收 `6b7d8a5cb1b7467db154f79d40305b94` 已通过。协作提交仍需认领有差异的路径，因此只将此验收回执记入独立文档提交，沿用 Run `1c83f507584a47779e9029b9bd45a74d`。

- **输入法候选续证（2026-11-15）**：Task `ime-search-candidate-position` 对候选 `b43b0526`（原批次 `e9de509e81f74f608fe6ae5408402da5`、Run `0c528b8495b642cbb3e8819324cd1d00`、验收 `1390831ccd334b0ab236583aa5f93b43`）登记用户复测未通过。用户在「添加组件」搜索框输入中文时，候选条上移后仍距搜索框下沿约 20 像素。用独立文档批次 `2339a0a4b2b746e49425b34d5316b5cc` 保存失败验收和本条协作记录，原候选编译及部署契约结果照存。协调提交缺少空 `verify` 入口，仍需要额外文档归档，无需重编或重跑正式测试即可保存此次验收。

- **滚轮音量提示续证（2026-11-15）**：同 [CF-003](#cf-003-任务关闭后同会话无法继续) 的后继任务。协作提交仍要求具体差异路径，事后实测通过与本次反馈通过文档轻量批次 `f9b027a781ee4664a6aec14a2550b229` 保存。增加了文档认领与归档操作，复用原 Run 的产品和测试结果。
- **发现时间与来源**：2026-11-05，CLI，Task `music-resource-attribution-20261105`；采样尝试 `cab65ec4`，最终产品Run `3f0feba1daae471b98535bab21146e90`、验收 `da8bbd8ab573452c82162d8d0db181cd`，热点提交 `7637193a`。归档批次 `f3feb142ca9d4c7fadeec31aadfd28cd`。
- **现象与证据（源码确认，未执行已知失败命令）**：`.agents/rules/delivery.md` 要求无代码修改的后续验收创建独立 `verify`，允许空提交；`build_manager.ps1` 的 `commit` 没有空提交参数，`build_ownership.ps1::Invoke-OwnedCommit` 要求非空路径并调用 `git commit --only`，没有 `--allow-empty`。目标路径已提交且无差异时，入口不能直接记录所需空验收；不能把其他暂存内容纳入来满足提交。
- **效率影响与状态**：P2，增加收尾调查及归档步骤，没有因此配置、编译或重跑通过测试；额外耗时/token未测量。本任务在独立verify提交中纳入本条真实反馈，并绑定原采样与用户验收，保留此前try历史，没有修改协作实现或绕过Git事务。
- **下一步**：为纯验收提供显式空提交入口，校验对应Task、原候选/文件身份、验收回执及暂存区隔离，继续持有协调器Git事务租约；没有真实文件修改时不为其创建产品候选或构建。当前为已确认、待实现，不声称入口已修复。

- **弹窗几何验收续证（2026-11-18）**：Task `code-health-6` 在批次 `eea61f9e35ab457295876ce81e47efbc` 修订 0 回填总表。并行提交 `4b2a31a73` 已保存该文件中完整的第 6 项验收行，随后本任务的协作提交返回 `no changes added to commit`。保留并行提交历史，并在独立 `verify` 提交中用本条记录绑定验收 `45926ce23e3e43a8a51f17dc151b81d3`。沿用原候选和实测结果。

### CF-022 冻结前空白检查遗漏未跟踪的新文件

- **来源**：2026-11-06，CLI，Task `task-63ff9aa5c5324bad9c8dd7ff4b445101`，批次 `08a35cc2146c4d2f9578b28b9968d079` 修订 0，Run `db432d2617b34e34aa2b10c52d93be69`。
- **实测与源码**：冻结前 `git diff --check` 未报告未跟踪的五子棋 `main.lua`。标准 Release 和五项测试通过后，协作提交对认领的新文件执行 `git add --intent-to-add`，随后拒绝提交并报告 `main.lua:226: new blank line at EOF`。原错误已留在任务目录。`Invoke-LightCheck` 的空白检查也调用 `git diff --check`，后续的未跟踪文件枚举仅用于脚本及 JSON 语法检查。
- **影响与下一步**：先保存已通过构建的宿主改动，再在用户要求调整卡片位置的新编辑修订去掉尾部空行。未为空白单独重编。可在冻结前对认领的未跟踪文本补只读空白检查，使检查覆盖与提交一致。当前未修改检查器。

- **渲染上下文续证（2026-11-19）**：Task `task-d0e3e98f9309441b8698f53290775176`，批次 `99d0c35bf0cf45edac560a2809bc7824` 修订 0，Run `acefe323ca3a4ba0a873cdf37e93c515` 的标准 Release、四项测试及两份组件预览像素对照通过。冻结后提交才报告 `src/widget/view/widget_render_host_context.cpp:151: new blank line at EOF`。后续批次 `a4b515724bec494d9fe2bb594f27042c` 合并宿主输入改动，修正该空行并在冻结前直接检查认领的新文件。未为空白单独编译。

### CF-023 DSH 插件精确版本限制阻止宿主升级

- **来源**：2026-11-10，用户反馈，Task `dsh-plugin-compat`，批次 `d054afdc50304618ae146a73f22c1571` 修订 0。DSH `0.2.2-rc.1` 的桌面插件页显示协作插件异常。
- **实测与影响**：调用本机 DSH `evaluatePluginCompatibility`，旧插件 `0.2.27` 的三个 DSH peer 均因锁定 `0.2.1-rc.5` 被拒。宿主升级后需要额外维护插件版本才能重新加载协作功能。预检对照保存在 `.codex-probes/dsh-plugin-compat/admission.txt`。
- **处理**：`0.2.28` 由 `engines.dsh` 统一声明 `>=0.2.1-rc.5 <0.3.0-0`。当前宿主及范围内的预发行和正式样本通过预检，低于基线和 `0.3.0` 系列样本被拒。以后遇到实际 API 或协议不兼容时再调整代码或范围。
- **用户反馈**：更新后回复“没问题了”。具体的 Host 回执和面板加载版本以 DSH 当次显示为准。

### CF-024 同一候选槽的局部续修重编多个宿主模块

- **PowerShell 安装路径变化（2026-12-19）**。Task `fix-taskbar-recovery-1219` 通过 `scripts/build.bat ready-and-wait` 执行批次 `39cf42d61b0044f5bc790ac90eafc634` 修订 0，Run `cdc3a07f43d041ce9d36443397508e62` 与上次 `195358b149544eabad4cb5a9608d4a74` 复用槽 `a32a06cfeb995ec8-batches`。只复制 3 个文件并保留 3294 个，产品日志仍出现编译器识别、`cmake_pch.cxx` 和 `app_keyboard_input.cpp`。两份快照的工具及环境仅 PATH 和 Codex 随附的 `pwsh.exe` 路径变化，文件 SHA-256 相同。旧编译摘要保留该路径，导致配置标记清空并触发 `--fresh`。
- **处理与验证**。批次 `0d16fdddfa2342108c38a42340be973a` 将有效 SHA-256 对应的 PowerShell 路径排除在编译缓存判定之外，完整快照仍绑定路径。用上述两次归档快照回放，旧编译摘要不同，新摘要一致。隔离副本保留了主工程与 Win32 的已配置项，工具、SDK 和编译参数变化仍清空配置项。下次正常增量构建时核对是否仍因同一原因触发 `--fresh`，本轮未额外编译。

- **Dock 悬停绘制续证（2026-12-16）**。Task `dock-video-1216` 通过 `ready-and-wait` 执行批次 `44c46479290a4ceca94fbea0f2871d51` 修订 0。Run `3839977d22854457854d547ebdade307` 与前次激活的 `49bbdb917d3c48e38745d6de2165defb` 使用同一候选槽。按冻结清单的路径和 SHA-256 比对，除小猫开发资产和社区包外只有 `src/core/dock.cpp` 变化。本轮产品日志重新识别 MSVC，并列出 `app_keyboard_input.cpp`、`widget_folder_search.cpp` 和 `main.cpp` 的编译。Release、激活和定向回归通过。缓存失效原因待核对，下一步检查候选槽配置缓存的保留条件。未为取证重建。

- **菜单提示局部修改重编其他模块（2026-12-11）**。Task `task-b656ee67c0de4459a817832dd691b231` 的批次 `3b746c68b3c041c3833cfd833827862f` 修订 0、Run `1dffb442d38741859b97477d168a02eb` 与前次已激活 Run `506b07f1d9c5401db096256cc09f7089` 使用同一候选槽。比较冻结清单，内容差异只有 `modern_menu.cpp` 和本反馈文档。产品日志仍列出了 `app_keyboard_input.cpp`、`widget_folder_search.cpp`、`main.cpp` 等编译项。Release 和激活通过，保留两次日志；待核对具体缓存失效来源，没有为记录重跑构建。

- **弹窗输入遮挡续证（2026-11-30）**：Task `widget-popup-input`、批次 `b7d2d483ad954d02839e065591beec98`、Run `480c3503b2604186a195607d8db3fbae`，入口为 `ready-and-wait`。本任务在 `app/app.h` 增加一处私有遮挡判断声明。产品日志 `b7d2d483ad954d02839e065591beec98.log.product.log` 记录候选槽生成 `SnowDesktopHostPch.lib`，并编译本任务未修改的 `app_clipboard_interaction.cpp` 和 `app_menu_icons.cpp`。沿用原 Run，Release 和两项定向测试通过。公共 PCH 的单独重编成本待测。后续可评估将纯弹窗几何判定移到使用文件的依赖范围。

- **触屏模拟绑定头文件续证（2026-11-27）**：Task `task-0ab8bb1df6694336a217d1407668edd0`、批次 `5ba98de0e12d47eca3af365af2682fbe`、Run `ccdbc03c510d4129a0c3d4999f5bbdab` 以 `ready-and-wait` 在候选槽 `a32a06cfeb995ec8-batches` 构建。产品日志记录了未改动的 `app_drag_preview_window.cpp` 和 `app_file_drop_presentation.cpp` 参与编译。源码确认 `app/app.h` 经 `settings/general_settings_types.h` 引入 `ui/input/touch_simulator.h`，通用设置类型为默认键常量引入的头还承载模拟器校验、运行入口和录入标记。后续可把通用设置对该头的依赖收窄到绑定默认值。本轮未单独测量重编成本，续修仅由原 Run 的 C2397 触发。

- **组件局部刷新候选续证（2026-11-20）**：Task `task-edbf89c2988e40f28ac1cdb235b8c253`、批次 `b1a733fa04d6491280d13c55e4ec35e9` 修订 0、Run `dfc45d351d544a51814850d071891989`。改动涉及 `app/app.h` 和其包含的 `composition_state_types.h`。产品日志 `b1a733fa04d6491280d13c55e4ec35e9.log.product.log` 记录重新生成 `SnowDesktopHostPch.lib`，随后编译本任务未修改的 `app_clipboard_interaction.cpp` 和 `app_menu_icons.cpp`。源码确认这些编译单元共用宿主 PCH，额外成本未单独测量。沿用原 Run，后续评估将局部绘制状态与组合根头的依赖收窄。

- **来源**：2026-11-10，CLI，Task `calendar-ics-subscriptions-20261110`。对照批次 `6935a08f187f4e5ab54942c412c905be` 修订 2、Run `c77d7675a5e74747bdfd3ad852dc8080` 与续修批次 `b4e75fc6e1ac437ba0dbe344b5a46e23` 修订 4、Run `f5f1d056ef664e27ae2ed219cbcb4835`，入口均为 `scripts/build.bat ready-and-wait`。
- **实测与影响**：本任务在两轮间只调整 `calendar_ics.cpp` 的两处 libical 调用。两轮产品日志均指向同一候选槽 `a32a06cfeb995ec8-batches`，后一轮记录了 `settings_ipc_backends.cpp`、`App.xaml.cpp` 和多份 WinUI 设置页源码的编译。原件为 `.build/collaboration/<批次>.log.product.log`。已观察到重编；其他冻结输入、生成文件和 MSBuild 依赖的触发链待核实，额外耗时未单独测量。
- **Win+D 续修补证（2026-11-13）**：Task `task-64befa60faef4ee0a9686c204a93ac37`，批次 `b7ab8c14c7a441f5bf810fc12fe066dd` 修订 0、Run `748c845e73814f82aaacb12da4655dfa`，入口 `scripts/build.bat ready-and-wait`。同一候选槽的产品日志记录本轮未修改的 `app_background_menu.cpp`、`app_clipboard_interaction.cpp` 和 `app_icon_loader.cpp` 重新编译。源码确认本轮修改的 `floating_dock_rules.h` 由 `app/app.h` 包含，多个宿主目标复用同一宿主 PCH。该包含链会扩大此头文件修改的重编范围，未单独测量其成本。原 Run 已通过，未追加构建。
- **图标交付修订补证（2026-11-15）**：Task `task-085eddd4e7e84de0b8f1dbda00e78fea`、批次 `c364ce3a23f44979b3dfe94f9f01b776` 修订 0、Run `c4ec5646568e428581fc02f513b2b1e7`，入口 `scripts/build.bat ready-and-wait`。图标队列头由 `app/app.h` 包含，产品日志记录 PCH 以及未改动的 `app_clipboard_interaction.cpp`、`app_hit_testing.cpp` 编译。完整产品阶段耗时 861.462 秒，包含配置、编译、链接和产物整理，尚未分离头文件的单项成本。测试配置另记 2.8 秒，关联 CF-015。Release 与两项定向测试通过。后续评估将图像交付与分类提交的非模板实现移出宿主 PCH 包含链。
- **下一步**：比较日历续修两次冻结输入的 MSBuild 增量判据。Dock 层级策略下次调整时评估将其模板移到实际调用点使用的头文件，缩小后续修改的影响范围。

- **弹窗过渡补证（2026-11-15）**：Task popup-new-item-animation，批次 52ec2edf1f404ddf9767db3f29d482f9 修订 0、Run 8cbc6a26035240dfaee1ecec50caeda5，入口 ready-and-wait。弹窗运行时过渡改动涉及 core/widget.h；产品日志记录了本批未修改的 app_hit_testing.cpp 编译。Release 产品构建阶段共 420.758 秒，包含配置、编译、链接与整理，两项定向行为测试通过。仅确认超出任务改动单元的重编，未拆分头文件、其他共享输入与单项目的成本。

- **目录绘制续修补证（2026-11-16）**：Task `task-73694d317c60435baadfe2e7e2ff0863`，以同一入口比较批次 `eec01ffbe02343f2986f9501b6ca617f`、Run `a119d5f5cbe240e49ca0fc2f84d765ff` 与批次 `30ec8ae4f6534ed196c90298d533c9f0`、Run `d9d61e9dcab845c89eef858ff8048a1f`，两批修订均为 0，产品日志均指向 `a32a06cfeb995ec8-batches`。后一批任务差异仅含三个 `.cpp`，产品日志从 2 条 `app_*.cpp` 编译行增至 128 条，并重新探测 C++ 编译器 ABI。产品阶段总耗时分别为 83.508 秒和 865.153 秒，含配置、编译、链接和整理。两批 Release 和定向检查均通过。触发重新配置和扩大编译的原因待查，尚未将两批总耗时的差额归于单一原因。本条复用现有日志，无追加构建。

- **空闲桌面补证（2026-11-17）**：Task `idle-desktop-visibility`，批次 `c2f3cda8ee704e2b8e14946249f7e1d7` 修订 0、Run `c3bb18646e63485a8b58f91e2e55e900`，入口 `ready-and-wait`。本任务改动四个文件，产品日志 `c2f3cda8ee704e2b8e14946249f7e1d7.log.product.log` 还记录未改动的 `settings_window_host.cpp` 编译。源码确认修改的 `desktop_idle_hide.h` 由 `app/app.h` 包含。产品 `build-targets` 阶段记录 671.979 秒（Run 的 `stages.*.jsonl`），设置目标的实际失效链和单独成本待核对。Release 和三项定向测试通过，直接复用原 Run 记录。

### CF-025 文件观察提前结束

- **冻结提交被已交接文件挡住（2026-12-22）**。Task `native-storage-host` 批次 `9d14ac126ab841748af6edc95351018b`、Run `e64da142f91e446281d5f86eae5cda59` 通过 Release 与 18 项定向测试。`commit -Files` 没有包含已由状态栏任务续改的 `src/app/features/app_control_elements.cpp`，仍返回 `Claimed source changed after ready; frozen Git checkpoint refused. Begin/claim the new revision.`。在批次 `28dcee59c55d46f38b0ac949c26f624c` 重新认领待提交路径，核对 35 个文件的 SHA-256 与原候选一致，保存为 `a3d69cd27` 后释放。复用原 Run，无需重新编译。建议对实际提交路径检查冻结摘要，对已交接路径保留所有权变更记录。

- **状态栏排序文件等待中断（2026-12-22）**。Task `status-metrics-middle-sort` 在批次 `e69fc3b87dff4ae2b6da26d50266509f` 的 `ime-shortcut-revert` 持有状态栏实现和头文件期间执行 `watch wait --condition files`。前台工具中断，票据 `a8f469f36c097d053ab15604e8562bc3` 报告 `Worker exited. Explicit resume is required; editors were not completed.`。确认原进程已退出后用 `watch resume` 和同票据 `watch wait` 续接。批次 `28dcee59c55d46f38b0ac949c26f624c` 首次认领控制协议等路径时，前批 `9d14ac126ab841748af6edc95351018b` 尚有未提交修改，返回 `Newly claimed paths already have changes; review/adopt them explicitly with -AdoptExistingChanges. No claim was changed.`。先单独认领干净路径，保留对方修改。原票据第二次观察在 6640c68ba 后返回 eligible，已取得两个状态栏文件。协议文件在 a3d69cd27 后仍由原任务认领，单独观察剩余路径。中断原因未确认，未为此另起构建。后续可在中断回执中附上原票据的恢复命令。

- **编辑中途需要同批已认领文件（2026-12-12）**。Task `desktop-content-ownership-1212` 在批次 `09b85282147e4606aa34a2dc0c38a461` 与 `auto-arrange-review-fixes-1212` 的预览和执行文件冲突。为避免自身编辑挡住前序提交，临存并撤回自己的八个文件差异，使用 `recover -ConfirmStopped` 退出自身登记。原 `watch wait --condition files` 票据 `58c013b2cde339cae3718e56b3d9a55c` 在前序提交 `4bdc81c23` 后返回，批次 `2d02523dffef4090a0a7271f75c82fb9` 重新认领并恢复成功。文件观察未提前结束。可评估在首次认领冲突时提供退出自身空登记并转入文件等待的入口，减少分批暂存和恢复操作。

- **同一菜单文件的前序归属释放（2026-12-11）**。Task `task-c0612c111c9544d0baf919b8fa23b051` 保存标准箭头版本后，需要修改 `src/ui/menu/modern_menu.cpp` 接入左侧标题。该文件由 `builtin-menu-state-latency` 在 Run `cfcdcf1df15548cfad714dea405668c6` 中持有。原前台文件票据 `f21601aa4b38ffa2f2956fc11c04716f` 返回 `eligible` 后，续修批次 `2d70ce2157ca48dd98d6d82cc26ef01d` 修订 2 原子认领并完成接线，和前批原生对话框失败项的补验共享 Run `506b07f1d9c5401db096256cc09f7089`。完整保留两个 Run 的归属和结果。

- **冻结提交被其他认领路径的修改挡住（2026-12-11）**：翻页菜单 Task `task-98b2b1c51e1c4a238303b45fbb00905f` 的续修批次 `c7fcf2ed4b2943d7afd0873157a56f3f` 修订 3、Run `aafebe9385c6415fa4c07d03dd32cab8` 通过 Release 与定向测试。提交仅列 `src/app/menus/app_background_menu.cpp`，因仍在原认领范围内的 `modern_menu.cpp` 已由动效任务接手续改，返回 `Claimed source changed after ready; frozen Git checkpoint refused.`。在批次 `31d0d91b988d4301ac41d1b2ff19d23e` 只重新认领待提交源码，并与原候选比对 SHA-256 后保存为 `c97c5e8ea`。没有因此重新编译。后续可评估按提交路径核对冻结摘要和交接状态，保留其他认领路径的证据。

- **取消预览重播后的说明接线（2026-12-11）**。Task `animation-speed-disclosure-layout` 在批次 `1855e41d12354ffb9c629051f89f4e81` 修订 0 的认领被拒绝，`control_settings_guidance.h` 含 Dock 从 Run `e5da12dcc4c845d6a25dfe4956416e29` 带回的待提交说明。经用户授权交给原认领者应用两行补丁，逆向检查通过。保留双方归属，共用原续修窗口。同时保留本地化预检问题 `52967c5737db4c19a5057844baa3fd54`，关联 Dock 的两条产品名称译文。

- **子菜单与动画倍率共用候选（2026-12-10）**。Task `context-submenu-slide-down` 在批次 `978d980d71d6480fb7a5547203d9e3ee` 修订 1 需要修改七处 Dock 与 Windows 库已认领的接线文件。两名认领者标记就绪后，Git 仍显示七处有未提交差异。为避免占住编辑屏障，暂存了 25 处倍率源码差异、13 个语言覆盖及两份共享路径补丁。收到跨聊天协调授权后，在冻结前恢复倍率改动，请原认领者分别接入。交接保留了各自源码归属，未额外启动构建。就绪状态与可安全追加少量改动仍是两个条件，准备分批与恢复同批发生了两轮逐键语言事务。

- **库位置与 Dock 共用接线（2026-12-10）**。Task `windows-library-folder-views` 在批次 `78778e0c48d54f0ca529e2080be2c7bf` 修订 0 的 `claim` 先后遇到 `Active file edit conflicts with dock-native-desktop-storage`。涉及拖放、目录快照和输入路径。先依 `task-list -Files` 建立实际归属并认领库解析与视图模块。前台文件观察票据 `6417234dd9fe2aa11e2d70aa83a197b9` 保留等待记录。经用户授权向 Dock 聊天发送一次定向协调，由原认领者接入五个共享文件的补丁。接线前 `git apply --check` 与接线后 `git apply --reverse --check` 均通过。共享路径保持原归属，两项工作复用共同候选。
  续修批次 `153930843b714e55ae9f1a526ab605ac` 修订 3 在冻结前返回 `Declared inputs changed after ready for windows-library-folder-views; reopen and update plan.`，本轮未创建 Run。核对五文件库接线的逆向补丁仍可应用及自有路径差异后，沿原批次重报修订 4。保留跨任务实际构建依赖，未另起构建。

- **符号解析文件的活动认领（2026-12-10）**。Task `win-m-minimize-animation` 在批次 `56a368ee11984082b999fc1efe1febca` 的首次 `claim` 因 `task-299f33d9dd324fd182193c2a0099b279` 正编辑 `src/taskbar_hook/taskbar_symbol_resolver.cpp` 而拒绝。先认领互不重叠的代码，再改用 Windows 提供的任务栏热键消息与现有 Hook 入口，保留对方的缓存时效修改和 Win+D 符号流程，未为此重交候选。

- **自启优先级接线等待（2026-12-08）**。Task `startup-task-priority-20261208` 在批次 `454f4a09c65442f696f27e2b63ed6d95` 修订 0 认领 `control_global_settings.cpp`、`control_settings_guidance.h`、`settings_ipc_values.h` 和 `settings_search_catalog.h` 时收到 `Newly claimed paths already have changes; review/adopt them explicitly with -AdoptExistingChanges. No claim was changed.`。四个文件仍有 `fusion-center-max-width` 的改动。保留自有补丁及语言条目，撤回本轮编辑后，文件观察票据 `93b0d7f25c5291a81ee9905476c434b8` 返回 `ValueError: observation unavailable; no registration changed.`。随后确认前序批次已启动 Run `ab5a71ed6da043efacdfe1320d79124d`，在新窗口 `84e5e2dcd474482da25b5c9d218d5efc` 恢复无冲突改动。前序提交 `3fe442118` 后，新票据 `5e1cea0380e3de8105b0f8260fcf87aa` 返回 `eligible`，四文件正常认领。建议保留观察失败的具体条件和诊断路径，并评估在同批按补丁接线时保留各自提交边界。未为此另开构建或估算等待成本。

- **Dock 编译警告跨批次续证（2026-12-04）**。滚动锚定 Task `task-c713887c30d0494c93feed46655f5724` 的 Run `91506305d54a4475af7f12995a2b320a` 在 `src/core/dock.cpp` 报 C4456，新增的局部 `start` 遮蔽已有同名变量。第一次重开时下一批已等待其他编辑者，随后返回 `A Git transaction is running; retry after its receipt is durable.`。该文件由 `dock-drop-indicator-20261204` 编辑并冻结，第二个共享 Run `c8a4535288e9465eb1b8bfe917a1a0c7` 因其独立改动再次编译该文件，复现同一警告。警告修正等待其路径提交后接入下一共同批次；已通过的行为测试可按对应输入和结果复用。可评估在冻结前提供按补丁范围交接已定位的编译诊断，减少同一源码警告跨批次重编。

- **同批菜单输入续证（2026-12-04）**。Task `task-be8a87a3dbe148dfb92c1a7d3a203988` 在批次 `d6189ad122f44be4bab18279e430ec92` 修订 0 更新了已认领的菜单源码。同批 `bar-widget-catalogue-maintenance-dec04` 的就绪计划包含该源码，`ready-and-wait` 冻结前返回 `Declared inputs changed after ready for bar-widget-catalogue-maintenance-dec04; reopen and update plan.`。保留交接 `f26878f30ec04f9185b5a807aeeae546`。来源任务重报修订 1 后，原批次启动 Run `ea2530af4f9e4e588b2022cb41bb2cfd`。定向事件 1082 已写入，首次冻结拒绝没有创建 Run。此次通过重新声明恢复共享编译。后续可在保持输入校验的前提下提前提示仍在编辑的读入路径。

- **状态栏拖拽与右键菜单交接（2026-12-02）**：Task `statusbar-drop-indicator` 在批次 `ce5b8b8086c1452797f5d3563bc1c5af` 修订 0 的首次 `claim` 返回 `Active file edit conflicts with task-f9da87b6692f4b58970f56063e80ff21: src/app/features/app_status_bar.cpp / src/app/features/app_status_bar.cpp.` 路径查询也确认同一编辑者持有 `src/system/status_bar/status_bar.cpp`。先实现八个无冲突源码路径和逐键语言更新，再经用户授权用定向事件 1081 和聊天消息移交两文件的接线补丁。原认领者已在共同批次接入，保留对应源码归属。交接记录为 `e248461e105e4e65b8e5e97896ac5f3c`。

- **交接后计划输入再次变更（2026-11-28）**：Task `dock-monitor-profiles-window-titles`、批次 `2164b91d5c5a4e009d4c33ea7d637563` 修订 0。已就绪来源交接 `src/core/dock.cpp` 后，同批成员另一次就绪计划仍把该文件列为读入依赖。接手方完成合法编辑，首次共同冻结返回 `Declared inputs changed after ready for dock-edge-folder-layout; reopen and update plan.`，未创建 Run。来源成员重开修订并重报计划后，同一批次产生 Run `62751a034269475499a9fde5de1996cf`。保留交接问题 `f932d98d86c446cc91866ab5058bbbb6`。后续评估就绪计划声明读入仍在编辑的交接文件时，能否保留冻结前自动复核并提前提示。未开额外编译槽。

- **桌面落位续证（2026-11-24）**：Task `desktop-icon-drop-edge` 首次在 `349720808e0f4fb98eff77d3602bf38a` 修订 0 认领 `app_internal_drop_release.cpp`，因前序 Run `ae7256273f10455ea111b272e9f44f74` 的改动待提交，收到 `Newly claimed paths already have changes; review/adopt them explicitly with -AdoptExistingChanges. No claim was changed.`。文件票据 `45b8c443ec5e8040d7e3b08c3f46a283` 在前序提交后返回 `eligible`，随后同一文件被 `large-icon-drag-copy` 认领以修正 C4456，第二次认领因活动冲突被拒。两次均撤回本任务的空编辑登记，避免阻塞共享批次。警告修订 Run `820a4fe7f0ef43019f11df693798f314` 完成后，另用只读 Git 观察等到 `e1bee0329` 写入，再安全认领；文件观察目前仍无法等待前序已冻结改动提交。

- **剪贴板接口续证（2026-11-20）**：Task `clipboard-original-size`、批次 `d1b98672072b4fc9999a870e52761ae0` 修订 0。两处 Lua 公共接口文件由同批 `ai-settings-disclosure` 编辑。对方就绪后，`claim -Add` 从活动归属冲突变为 `Newly claimed paths already have changes; review/adopt them explicitly with -AdoptExistingChanges. No claim was changed.`。本任务将自有差异保存为可复原补丁并撤回自身编辑，允许前序冻结和提交后再认领；保留对方归属。共享文件仍缺少同批次按补丁交接的路径。

- **Dock 设置说明交接续证（2026-11-27）**：Task `task-de8ccad35e8842a6b5b2eafc26ccc1de` 与 `dock-free-order-separators` 在批次 `b9eb9891e100492a9d9fcdc0eff60bfa` 修订 0 分别等待 `src/settings/control_settings_guidance.h` 和 `src/core/dock.cpp`。前者的 `claim -Add` 返回 `Active file edit conflicts with dock-free-order-separators`，本地交接记于 issue `7535d730dc024ca0a1a582ce899c8339`。票据 `ad92614c39a04c6ae2d4e7971705adac` 返回 `eligible` 后，本任务核对对方已撤回、目标文件与 HEAD 一致，重新认领成功。未接手对方差异或重复构建。后续可评估对互等路径提供显式交接，保留各自变更和归属记录。

- **Dock 冻结提交交接续证（2026-11-27）** Task `dock-free-order-separators` 的批次 `8e8003920f5245248c9d280f853ce467` 修订 0、Run `a6bce9f75b604da495762e80ea85dbb7` 构建、激活和 5 项检查均通过。随后设置说明文件在批次 `eb20c4c8701f45f2acc70d5259dae31e` 被另一任务认领，原批次 `commit` 返回 `Checkpoint scope was handed off after ready; commit through the current owner.`。本任务补录认领未变的 Dock 模型并保存为 `cb78817c0`，沿用原验证。共享说明按当前归属收尾。后续可评估将冻结提交的交接保护限定到本次选择的路径。

- **托盘冻结提交交接续证（2026-11-30）**：Task `multi-tray-panels` 的批次 `68e91bbf67e84181a47c67cd73ddd4c3` 修订 3、Run `665a9293f0c249f8a54cc70e1acedeaf` 已通过。另一个成员接手本反馈文件后，只选择托盘源码的 `commit -Files` 仍返回 `Checkpoint scope was handed off after ready; commit through the current owner.`。同 Task 在批次 `f03958387df54025bc2a4bc4f452c733` 重新认领未变的源码并提交 `bc873e546`，沿用原证据。交接保护仍基于整个检查点范围。

- **桌面渲染文件交接续证（2026-12-05）**。Task `task-2b907f26f62042e6b3c27749961df0b6` 在批次 `62bd14061371491baa301aef5bf5c17f` 修订 0 就绪后，将 `src/app/render/app_scene_render.cpp` 交接给同批的游戏模式任务。Run `9f54f0a7b4b4434db98b71d53619b981` 的 Release 构建、激活和 15 项定向回归通过。来源 Task 的冻结 `commit -Files` 返回 `Claimed source changed after ready; frozen Git checkpoint refused.`。按候选清单核对原认领的 37 个文件，当前字节摘要全部匹配，差异发生在来源 Git 检查点与交接后的冻结输入之间。接手方在 `0e1cd5a99` 保存渲染文件，来源 Task 在 `6ebd5eb392ad4334bd63f827ffe82898` 重新认领并提交其余路径为 `41b9f320b`。首次续提遇到 `.git/index.lock` 占用，锁释放后重试成功。沿用原候选结果，未重复构建。后续可按本次选定文件核对归属及冻结摘要，继续保护已交接路径。

- **Dock 层级修复续证（2026-11-20）**：Task `dock-reserve-stay-awake` 的 `watch wait --condition files` 票据 `68703a138607be8614812c5feae02916` 对 `src/app/shell/app_shell_menu.cpp` 返回 `eligible`，Git 仍显示前序 DSH 任务的未提交修改，批次 `c425238ece434a098799197476e18115`、Run `8defbaff90b44d84a3f2aafef62cc329` 当时仍在构建。沿原 Run 等待结果，用户授权接手后复用原验证回执提交 `eb4e3fa5`，再认领本次续修路径。文件票据仍需反映未提交的前序改动。

- **Dock 渐隐裁剪续证（2026-11-19）** Task `wgc-shadow-layering` 的票据 `e26ac202cc4a260223ea486d6bb06177` 对 `src/core/dock.cpp` 和状态栏视图返回 `eligible`。Git 仍显示前序阴影任务的 Dock 改动未提交。按实际归属先修改状态栏，待 `9ff48b4f2` 保存前序改动后认领 Dock，在批次 `cf0af9d5f44b4dc6b28381a62a4aa308` 合并验证。文件观察仍需区分窗口可用和路径可安全认领。

- **任务 4 实机验收收尾续证（2026-11-19）**：Task `task-40977fc85edd4847b361a242933a430d` 的票据 `0939f0570e30519dcdcb9f528b0e3ad1` 对 `CODE_HEALTH.md` 返回 `eligible`。Git 仍显示任务 14 未提交的启动登记。待原差异提交且文件可认领后补录任务 4 用户实测，无需重新构建。

- **组件历史保留总表续证（2026-11-19）**：Task `code-health-04-retain-two-versions` 在批次 `10342c557b8b418b9e5c319fb36c5465`、Run `160e3f59103f467d9b146a087970e686` 通过并提交代码后，票据 `6464e453a167aa3f455943ac65435fab` 对 `CODE_HEALTH.md` 返回 `eligible`。随即核对仍有任务 13 的未提交差异，保留其归属。扩展等待仍无法落盘总表，原验证见 `.codex-probes/code-health-04-retain-versions/verification.md`；待前序提交后补录，无需重新构建。

- **文件系统任务分流续证（2026-11-19）**：Task `code-health-13-fs-completion` 的票据 `6f988485f3fee716a5c07e8a586612f7` 对引擎实现、头和宿主源码清单返回 `eligible`。Git 仍显示 `widget_engine.cpp` 有任务 `code-health-04-retain-two-versions` 的待提交差异，前序候选 Run `160e3f59103f467d9b146a087970e686` 仍在构建。先完成隔离基线和模块草稿，等前序提交后认领。文件观察仍需覆盖待提交状态。

- **即时图片修复总表续证（2026-11-19）**：Task `task-52a0430b03e04412805a1170dfe1fa6a` 的票据 `a85ca53d88079df515e18d61d69b15a7` 对 `CODE_HEALTH.md` 返回 `eligible`，Git 仍有批次 `d4bfa2ee3f9644b19a087095b20b382a` 的任务 10 条目差异。保留前序任务改动，修复提交与验证继续使用 Run `6718d503f2d44f348d159b75ff49170c`。文件观察仍需覆盖待提交状态。

- **绘制拆分总表续证（2026-11-18）**：Task `task-52a0430b03e04412805a1170dfe1fa6a` 的票据 `6784a610cb17099267937141b22be044` 对 `CODE_HEALTH.md` 返回 `eligible`，Git 仍有任务 10 待提交改动。继续等待任务 10 提交 `7cd41ab2f` 后，重新认领总表成功。未接手其他任务改动，复用原构建。

- **同批待提交的宿主源清单（2026-11-18）**：Task `task-52a0430b03e04412805a1170dfe1fa6a` 在批次 `f1195bfc412947849d6ec0429042b1d1` 修订 1 认领 `cmake/sources/Host.cmake`，视图交互任务已就绪但尚待共同构建，清单仍有待提交改动。回执为 `Newly claimed paths already have changes; review/adopt them explicitly with -AdoptExistingChanges. No claim was changed.`。本轮复用已登记的视图和绘制编译单元，原批次继续共同验证。保留其他任务的清单修改和提交归属。后续需让结构文件待提交状态与编辑屏障可共同表达。

- **组件包总表续证（2026-11-18）**：Task `task-6d19c3ab79f94e3681f6115e6e070c7d` 的票据 `b8a18c9c8cb719807048e36450721b89` 对 `CODE_HEALTH.md` 返回 `eligible`，Git 仍有任务 2 的三行待提交修改。等待提交 `552cc495c` 后，新的视图任务仍持有文件，批次 `ecfd38b2c4194a50b3d275f7e63600a5` 的认领拒绝，已撤回本任务空登记。使用手册的 `watch wait --new` 取得新票据 `51ec61f169b7de697cc6904c472f492e`，在 `f1195bfc412947849d6ec0429042b1d1` 修订 0 认领成功。认领保护正常，未采用他人改动或追加构建。文件观察仍需同时反映归属和待提交状态。

- **共享反馈文件续证（2026-11-18）**：Task `task-8cba4c000221462ebf59fb8874728771` 的票据 `32be340b67a87d15dd81ac4bf5eb08aa` 对 `scripts/COLLABORATION_FEEDBACK.md` 提前返回 `eligible`。Git 核对时仍有 `widget-add-authorization` 的差异。等待前序提交后，在 `15b07c6e915b4527b7516aace8f95f47` 修订 0 重新认领成功。下一步仍是让文件票据能反映未提交状态。

- **原生任务接线续证（2026-11-18）**：Task `code-health-2` 用票据 `970a2ecb8a404fdc2a187258f3e6f275` 等 `cmake/sources/Host.cmake` 得到 `eligible`。视图树 Run `c164e4a479e344ee914b94684006e027` 已捕获该路径，Git 仍显示前序任务未提交。批次 `4a160c99953447c0a29e4c36b6833270` 修订 0 的 `claim -Add` 再次拒绝脏路径，未改变认领集合。等前序提交后接线，未接手文件或额外提交构建。文件票据仍需区分已冻结与已提交。

- **实测**：2026-11-10，Task `equal-width-dialog-buttons` 的 `watch wait --condition files` 票据 `60dbdd917961def6c363b541ea23f1ae` 返回 `eligible`。前序日历 Run `f829e893544f42b2848fc5c0ffd7cc13` 已冻结，`src/system/panel/system_panel_model.cpp` 仍有前序任务的待提交改动。Task 在批次 `781988dcbc324ac5a85d2030414f7234` 修订 0 执行 `claim`，收到 `Newly claimed paths already have changes; review/adopt them explicitly with -AdoptExistingChanges. No claim was changed.`
- **源码确认及处理**：`build_wait_tasks.py` 的 `files` 条件只核对当前窗口的编辑成员，未核对指定路径的 Git 状态。认领保护正常，本任务等待前序提交后再认领，未接手他人改动或为反馈重建。
- **下一步**：支持等待目标路径进入可安全认领的状态，区分前序冻结未提交、无归属的脏路径和显式接手，保留 `claim` 的原子复核。

- **验收回填续证（2026-11-18）**：Task `code-health-6` 的 `watch wait --condition files --files CODE_HEALTH.md` 票据 `c9b8e9ccfdf439c457f48fc5a48c4f3d` 在任务 3 的批次 `eeb100d8c50e4edf80b7a061bc44ce0c`、Run `47ceb61e103e4252b6ddce9637e73efc` 冻结后返回 `eligible`。该文件仍有任务 3 的未提交改动，任务 6 在批次 `9b0a6d2748dd4bf4a8599eb68735cc60` 修订 0 的认领被拒，原文为 `Newly claimed paths already have changes; review/adopt them explicitly with -AdoptExistingChanges. No claim was changed.`。撤回自身空登记，在本地等待前序提交后重新认领成功。本次回填复用既有构建和实测证据。

- **续证（2026-11-18）**：Task `code-health-20261118` 在剪贴板批次 `565e44309195466e9b02ff255cbe2c40` 已冻结期间，以 `watch wait --condition files --files src/app/app.h` 获得票据 `307f0fccdea4ecc3790b442b43fdafbc` 和 `eligible`。`git status` 与 `task-list.sourceChanges` 显示该路径仍有前序任务的未提交改动。没有重新认领或启动验证，得到用户授权后由文件所有者补齐声明，两项任务合用续修 Run `672af510c8b6475a85ffb8ed27dfbe08`。文件可安全认领的等待条件仍待处理。

- **视图树续证（2026-11-18）**：Task `code-health-03` 的文件票据 `e07811479072ae97f1ab95430430a2e4` 返回 `eligible` 后，Git 复核发现前序 Run `341657452b4841f2a3ee2a8a4359453b` 对 `cmake/sources/Host.cmake` 的修改仍待提交。本任务保留前序归属，以只读进程观察该路径与 HEAD 一致，再取得执行和编辑权。没有接手前序修改或为此重复构建。现有文件票据仍需补充等待待提交改动的条件。
- **栏组件编辑窗口续证（2026-12-01）**：Task `task-f9da87b6692f4b58970f56063e80ff21` 在批次 `d638c74cd1da4a93a80fd08b9a492eba` 修订 0 可编辑独立路径，`claim -Add` 对 `src/app/app.h` 返回 `Newly claimed paths already have changes; review/adopt them explicitly with -AdoptExistingChanges. No claim was changed.`。该文件由已就绪的 Explorer 任务认领，状态栏模型与显示文件由同批状态栏任务认领。本任务把 33 个跟踪路径和 5 个新文件分别保存成可恢复补丁与校验副本，仅撤回自己的编辑成员，让前序候选先冻结、提交。等待票据 `49a6cdb2ee52be41dac3c8b8797ab471` 观察原有重叠路径。沿用既有归属和构建执行权，待评估能否让有待交接路径的新任务在捕获前暂停自身编辑并保留空闲路径上的未验证代码，减少手工保存和恢复。

### CF-026 打包脚本变更阻止复验已保存候选

- **实测**：2026-11-10，CLI，Task `latest-build-application-tests-20261110`。对基线批次 `a24756f9d67342ee83e12d07abf1a112`（Run `940f541489f44c28a2b593f29622200d`）调用 `run invoke -Action tests -Mode verify -Fresh`，Run 提交前退出 2，报 `Snapshot requires a matching candidate execution toolset; capture the updated runtime first.`。原命令及错误见 `.codex-probes/latest-build-application-tests-20261110/verify-preflight-failure.txt`。
- **源码确认与影响**：`Assert-CandidateToolset` 检查 runner 中的全部脚本。原快照与当前 runner 文件的差异只有提交 `bb760455` 修改的 `deployment_payload.psm1` 和 `packaging_input.ps1`。原测试二进制和运行文件已通过本次提交前校验，但无法用原快照启动；需重新捕获并走同一编译槽的应用测试入口。
- **下一步**：评估让复验复用已保存、可校验的原执行工具集，或按实际测试工具依赖约束比较范围。保留快照、运行文件、测试定义和执行环境的身份校验。
- **本轮结果**：新快照 `865adbc4937546838693697adbee3fdb` 与基线相比只有两份打包脚本和本反馈文档变化。沿用候选编译槽执行应用全量 Run `aac77bfb00b14026a87d475e09636a96`，34/34 通过。新旧测试名称、定义摘要和测试程序 SHA-256 逐项一致，候选主程序 SHA-256 与 Steam Build `26565801` 一致。

### CF-027 常规页低频状态预览按控件序号定位

- **实测**：2026-11-12，Task `backup-status-render` 使用现有 Release 执行 `scripts/preview.bat settings -Page general -State general-notices -Appearance dark`，第一项报 `advanced-feature notice did not open`。原始回执见 `.codex-probes/backup-status-render/baseline-general-dark/result.txt`。
- **源码确认与影响**：`PageCards` 首项新增共用模块提示后，原预览按序号取得启动归属提示，导致整组高级功能和启动归属的离线截图未生成。
- **本轮处理**：续修批次 `2e5e4b1f63c14ed491b0d7334489e0cb` 修订 2 让每个样例只触发一类常规页提示，按页面内已打开且可见的提示取图。Run `e11c82a248d24bd08456cc14a09975dd` 的候选成功导出中文深色及德文浅色预览各 13 张，覆盖高级功能、展开的错误详情及启动归属。首轮失败回执保留。

### CF-028 Steam 打包将两种程序集布局误判为桥接程序过期

- **实测**：2026-11-12，Task `task-2b2217f910744f8c88a24073ce03b5da` 从已通过的 Run `f1d2e02206c04ed1af9eb7e676e1e0af` 打包，`steam-upload-dev` 在上传前报 `The Agent Skill Workshop CLI or Steam runtime is stale.`。原始日志为 `.codex-probes/issue-35-steam/upload-console.log`。
- **源码确认与影响**：构建先将 Bridge 复制到 Skill，再为主目录 Bridge 写入私有程序集依赖。两份 Bridge 的 `configuration` 返回同一版本及应用身份，两份 Steam DLL 的哈希一致。主目录 Bridge 配同目录 DLL 在独立目录启动报 WinError 14001。完整 EXE 哈希相等的检查拦住可用候选，重复构建无法保证消除布局差异。
- **处理与结果**：由同一候选 Bridge 生成两处打包副本，只在 Skill 副本移除私有程序集依赖，在打包时分别启动验证。用 `release.bat package-steam -ArtifactRun f1d2e02206c04ed1af9eb7e676e1e0af` 复用已保存 Release 候选成功生成 Steam ZIP，未重编宿主。

### CF-029 语言资源原子替换失败后缺少重试指引

- **实测**：2026-11-12，Task `task-8fea9da64f544f1c87c7b78d5944c644`，批次 `4e6ca21b417744518f859d8fc4941043` 修订 0。`scripts/build.bat resource apply` 对请求 `4e3f7ba01163b976c9f2e08763de5f7c` 写入 `lang/ja-JP.json` 时，临时文件原子替换报 `[WinError 5]`，当时尚未提交构建。
- **源码确认与处理**：`reconcile_resource_write` 比对磁盘内容和键归属，确认未发布后允许沿用原请求。按原参数重试，回执为 `applied`，继续其余语言。
- **影响与下一步**：首次错误缺少请求标识和恢复指引，批量应用脚本中断，需要读取事务回执、补续剩余条目。后续可在原子替换错误中打印同请求重试命令，保留现有端点校验。WinError 5 的底层来源待核实。
- **恢复续证（2026-12-03）**：Task `task-7fb6239621f74139a45fbf57cf6eea5c`，批次 `7f573cbd142a4bd8a01ff24746395348` 修订 0，`resource apply` 替换 `lang/es-ES.json` 遇到 `[WinError 5]`。回执保留请求 `4c4b6341d97ed6e602ba2188b7d2632b` 并打印了原参数。按回执重试后成功，继续其余语言。批量应用仍会在首个 I/O 错误处暂停；错误来源未核实。

### CF-030 链接中断后复用不完整的候选程序

- **实测（2026-11-13）**：Task `tray-menu-hover-popup`，批次 `1d39d51bf35648e784acdb91b9203d8c`、Run `bf51917ebf3c41d8aadfca35dfadfd85` 在链接阶段中断。续修批次 `ca7b49ddd3dd42b7978a3833698a3969` 修订 2、Run `7c2558930f82411e8aee8fff1e7adb37` 复用了先前的 2097152 字节 `SnowDesktop.exe`，整理阶段报 `mt.exe: c101008c ... The binary is not a valid Windows image.`，未激活也未运行 CTest。
- **处理与下一步**：在候选槽及编译锁内，把无效候选 EXE 移到本任务的忽略目录。续修批次 `eb37472cdf904edaa7da10e59e435e86`、Run `b56dd466039143cdb8ba2b89da328eef` 仍未链接，整理阶段报 `SnowDesktop build executable was not found`。随后在两把锁内归档该目标的 `link*.tlog`，保留对象文件，由批次 `603b065eb84e46539a32764c5b88228f` 重试。构建系统可在中断恢复时识别未完成的链接输出，同时使该产物和链接跟踪失效。本次未修改构建逻辑。

### CF-031 共同续修采用早先等待进程的工具链

- **实测（2026-11-16）**：Task `task-621263ef5e7742ee939c4464ed1932c0` 在 `ready-and-wait` 进程指定 `CMAKE_GENERATOR_TOOLSET=version=14.50.35717`。批次 `1f7ee821c03e4e1f95249baa0073689d` 修订 5 的 Run `58c7b61427ea40189904056036996f0c` 由已就绪的 `lua-clipboard` 等待进程提交。候选仍采用 `19.52.37029.0`，产品日志第 84–85 行重现 `shell_extension_menu.cpp` 的 `MSB6006`，其退出码为 `0xC00000FD`。
- **源码确认与下一步**：`build_manager.ps1` 在 `repair` 时启动已就绪成员的等待进程，后续任何等待方都可能提交 Run。为本次续修在启动继承等待进程前指定工具链。后续可在冻结前记录与比对实际工具链和候选所需值，提示等待进程上下文差异。原回执保留，本条未增加构建。
- **续修结果**：批次 `50b5b4d46a6644dd92c5a55a753acd49` 修订 7、Run `289c9d9fba8e4fea8e27776a35fc81cd` 在创建等待进程前传入两个 CMake 选择变量。产品日志第 11–12 行确认编译器为 `19.50.35740.0`，第 611–620 行记录 Shell 文件和静态库编译成功。Release 激活，同批 11 项定向检查通过。该结果证实本次恢复路径，协作器的提交前检查仍待完善。
- **默认工具链再次失败（2026-11-16）**：Task `dock-single-preview-anchor-20261116`、批次 `27d647c2f4494e6baf4b8888c1db0380` 修订 0、Run `4e6e544084eb4594b04bc186c82d58b0`。产品日志第 11–12 行显示默认 `19.52.37029.0`，第 549 行记录 Dock 所在 `SnowDesktopHost_app` 编译成功，第 623 行记录 `SnowDesktopHost_shell` 的 `MSB6006` 和 `0xC00000FD`，定向测试未执行。失败原件保留，续修批次 `cb8e98ab754e46d1bd8e7c029dd0a583` 在登记时选择 `14.50.35717`，复用上条恢复路径。下一步仍是候选冻结前核对工具链，避免已知失败占用构建槽。
- **触发输入续证（2026-11-16）**：Task `dock-thumbnail-hover-delay`。前述失败的本机转储记录 `c1xx.dll` 19.52.37029.0 调用栈反复进入相同帧后溢出。使用实际编译参数单独复现 `shell_extension_menu.cpp`；分别移除预编译头、依赖报告、优化和调试信息仍失败。二分定位 `AppendPackagedCommands` 后将递归 lambda 改为直接调用，语法检查和原 Release 参数的对象编译通过。临时证据留在该 Task 的忽略目录，正式候选验证独立存档。

- **受限等待方取得提交权（2026-11-19，实测）**：续修批次 `3a8d4d895033434698dc0cf85d35bf79` 中 `architecture-six-01-layout` 修订 3 通过前置检查并在受限前台等待。统筹随后在获批环境进入屏障，01 的前台取得提交权，stderr 报 `.git/snowdesktop-execution/budget.lock` Access denied。共同回执保存 `runId=null`、`inputCheck=not-run`。同一修正继续用继承成员的续修，获批入口填最后一项就绪，其他对话用只读 `wait`。这是提交者权限的具体证据，与前述工具链失配同属提交方环境选择。

### CF-032 已激活候选缺少显式回退入口

- **实测（2026-11-17）**：Task `task-e4a0d0c3ebf74ea0b6237b4e496324bd`，批次 `19bee344d45b4a8486a37c34505d841a` 修订 0、Run `3d9da96df836442bb0e9d321020d59a3` 激活后出现用户报告的泛白，用户授权恢复上一轮 Run `2db7d4c8173a434e93f80ae0f85802cd` 的效果。上一轮保存的运行目录已不可用。新 Run 激活回执中的备份 `SnowDesktop.exe` 仍在，SHA-256 与上一轮激活回执一致。
- **源码确认与影响**：`scripts/build_activate.ps1 -ArtifactRun` 只接受保存的完整运行包，并在新候选已激活时以 `superseded` 拒绝旧快照。该保护阻止迟到的自动激活，也没有专门的手动回退事务。本次通过批次 `6336fb9b19684a37a59003e1b9375aa0` 恢复相关源码并重新生成运行候选，未改协调状态或手工覆盖运行目录。
- **下一步**：提供明确指定当前 Run 和目标备份的回退入口。沿用输出租约，校验文件与当前激活身份，保留用户数据、启动状态和独立回退回执。

### CF-033 候选重编已知失败的共享源码

- **文件右键菜单重复捕获缺失的本地化头文件（2026-12-10）**。Run `a1ada4a9218e4725b92185a411c5f037` 与已排队的菜单续修 Run `ab8dce3719c04342a90eb5aa979c0ccb` 均在 `app_ole_drop_session.cpp:650/786` 报 C3861，`_LW` 无声明。后一 Run 开始时仍使用缺少 `common/l10n.h` 的冻结输入。已请求停止，终态仍为产品编译失败。见交接 `b71b4c6f4dba479992058887913cba19`。核对 Dock 续修 Run `cad4dadc913d4bb3bc58b07ac3e86745` 的冻结输入与 22 个菜单路径逐文件同字节，复用它的标准 Release 和激活结果，本地提交 `18e3117c4`。保留原诊断，未重新提交同字节的菜单构建。

- **原生排布设置断言续证（2026-12-07）**。批次 `bcfe8319099a4710b6480251857761c3` 的 Run `ccb2244ed0c3466fb31e43e5bf2265db` 和仅登记 Dock 菜单任务的批次 `22c5d8e6025840af8fb7089496fd8d62` 的 Run `09ac17ba4b904993a215c9fc3591a456` 均在 `control_settings_values.h:303` 报 C2338。Dock 快照中 `nativeDesktopArrangeSplitRows` 在说明表早于 `StartNewLine`，在 IPC 绑定表晚于该字段。两份失败输入的字节一致性尚未核对。交接 `c8bda635acd74de8a8ae0c6146b2a2af` 绑定设置归属任务，两路续修已合入 `df9d330e49e3449da43697863d08c6b9` 共享编译。后续可在执行前提示已归档的依赖诊断。

- **开始菜单拖入 Dock 续证（2026-12-07）**。批次 `d41ab8c0ebe54b25a7426f6182ec56c6` / Run `0e9c0a937350488fbe53c394fa1999cb` 与 `start-menu-dock-drop` 批次 `6a2ee9e3c4474e438454d802f3e739e3` / Run `77f79c421ca9493eaffedc565bafd416` 的产品日志均在 `app_item_sorting.cpp:238` 报 `_LW` 未声明（C3861）。两个失败输入的文件摘要未比对。归属任务已补 `common/l10n.h`，问题交接 `b408e12c64144454884267767321598d`。尝试合并续修时，归属批次 `3068ab075a374a268005286da345640b` 已冻结并在编译，Dock 拖放任务的续修 `18a3af3a9bcb4624abf45566f4d4c5ec` 保留原验证需求。

- **触屏菜单编译续证（2026-12-04）**。批次 `d6189ad122f44be4bab18279e430ec92` 的 Run `ea2530af4f9e4e588b2022cb41bb2cfd` 与 PDB 提示 Task `task-5a28870ba288499bb11b01f19817827f` 的批次 `4f961572437c4d58bd91acf9daa55848` 修订 0、Run `4582328423734cc79ad7e1ea12e3b2c8`，都在 `src/ui/menu/modern_menu.cpp:81` 和第 85 行报 C2513、C2678。冻结清单中该文件 SHA-256 同为 `58c03d2ed14237a038972d80ad0f2a46522e266b3e45cbdab617ea28a8260319`。第二批未能运行设置宿主测试，交接记录 `437b0200083c403f9cb213eb88ad2c1e`。菜单认领人已重命名与 Windows 宏冲突的 `near`，共享续修 Run `fcc3ba11f85c488e81344d8ffdbb1c5c` 的冻结输入含修正后的菜单和同字节的 PDB 设置改动。复用该 Run 核对结果，避免为同一改动另开编译。原始诊断保留在各批次产品日志。

- **Dock 缩略图任务续证（2026-12-03）**。批次 `ef8ed3ed554c45aeadad9954a5413b2b` 的 Run `76ccda3fc28b4dfabcfcbb9defa1a075` 和 Task `dock-admin-terminal-thumbnail` 的批次 `8db5b211efc5416b9a88ab96f0af6511`、Run `3172dfafe48e455f9618807aa7838b19` 均在 `control_settings_values.h:303` 报 C2338。原件确认后者在前者结果归档前冻结，两个失败输入的设置文件字节是否相同尚未核实。设置诊断已登记交接 `4a00f4501a6a41c5a9f1568b737641e8`。后续候选 `994e83a7949d44339bae8ed153161c65` 的 Run `31a39c7d24c84d808e1ca51966f70ad1` 产品编译退出码为 0，核对其 Dock 绘制文件的 SHA-256 后已复用该结果，未为这份记录再编译。下一步仍是候选开跑前核对已归档失败依赖，提示合批修复。

- **实测（2026-11-18）**：`code-health-20261118` 的批次 `df547424901b493b8d712f19a4311e36` / Run `2c77c63416304840915950ae07250aea` 首次报告 `app.h` 的 `IconLibrarySnapshot` 与 `IconLibraryRequest` 编译错误 C2039。随后 `task-6c5683a0092945dba05fdd04d901325f` 的批次 `565e44309195466e9b02ff255cbe2c40` 修订 0 / Run `b22db32355fa4780bde1e23c03e282f4` 经 `ready-and-wait` 运行标准 Release，再次报告同一错误。两次原始诊断保存在各自的 `.log.product.log`。
- **源码与影响**：相邻任务的全树快照均包含同一未修正的类型可见性问题。第二轮再次配置和编译后失败，且修复所需的 `app.h` 由剪贴板任务认领。两任务将声明和调用方分开认领，共用续修批次 `db1f743709e343fcab58855ace19e930`。
- **复现（2026-11-27）**：Dock 批次 `9765ada44a2041a0bc7ef0b72a0d1c6e` / Run `40c8c3cb1ad4470d9e0a2ee4fe3c3ccf` 与 `touch-group-tab-drag-20261127` 批次 `bbe81579d52748c4a3e90e6acccab09b` / Run `528a95d6efc44652bfcf40addb3cf561` 均在产品编译报告 `app_dock_render.cpp:742` 的 `verticalDock` C2065、`app_dock_window_tracking.cpp:963` 的 C2665 和 `RunningWindowCandidate.thumbnail` C2039。两批的 `.log.product.log` 保留原始诊断。第二次编译再次被同一组错误阻断，未运行测试。触屏任务的定向语法检查通过，已登记 Issue `4449b3e54607481f9d898ce9aaad5576` 并沿续修批次 `30654924871948258fb023b718b63438` 验证。
- **双屏 Dock 续证（2026-11-30）**：Task `dock-monitor-edge-animation` 的批次 `d0b607e143b94a76aa0772a0e3cb2c94` / Run `8386033695ca423fb42fac8c09f8f672` 与已接收追加需求的批次 `7ec041a66e214241a01b0ef018e7de89` / Run `6093d55e37f3470ea18363e10eead1db` 均因 `StatusBarSettings` 绑定与说明顺序触发 C2338，保留两份产品日志。后一个快照在定位首个失败前已经冻结。尝试用 `repair` 导入第二个失败来源，返回 `This requester already has another active registration; use its current batch/revision instead of reopening it from another parent.`。复用活跃续修批次 `68e91bbf67e84181a47c67cd73ddd4c3` 修订 2，集中重报两批范围；Run `665a9293f0c249f8a54cc70e1acedeaf` 构建、激活和两项共享检查通过。交接见 `36261e0b8ab24ce89036efa3190a0091`，本次只补记既有结果。
- **集合隐私续证（2026-12-01）**。`monitor-scope-checkboxes` 等任务的批次 `f09cdeab7dff416f948506192d3860af` / Run `b66399ac87d74006b8c75b7c888e4b52` 与 `privacy-tile-appearance` 的批次 `e8f7149a81034261b548d91a52204c2f` / Run `419ea45e9a974bd1b894bd100359dd84` 的产品日志均报设置绑定说明断言 C2338。后批在前批归档之前冻结，两批输入字节是否相同待核对。后批也报本任务独立的 C3861。设置诊断登记协作问题 `22857e2485114598b32162b6270fd060`，隐私改动并入续修批次 `1a8a869b936f410f8b3ddd9aaba74e22`。
- **下一步**：检查排队候选的失败依赖指纹能否与已保存的编译诊断匹配，在启动前提供共享续修提示。保留快照边界与原失败证据。依赖匹配能力待评估。

### CF-034 首次激活时宿主控制窗口不可用

- 2026-11-18，Task `code-health-03` 的批次 `eeb100d8c50e4edf80b7a061bc44ce0c` 修订 0、Run `47ceb61e103e4252b6ddce9637e73efc` 构建与定向回归通过，批次回执的首次激活错误为 `The target application is running without its control window; runtime was retained.`
- 同一 Run 经 `scripts/build_activate.ps1 -ArtifactRun` 补切成功，已核对本机 EXE 与保存产物的 SHA-256。多执行一次激活，保留首次失败和恢复回执。原因待核实，后续可评估在控制窗口暂不可用时直接返回同一候选的补切指令。

- **正常退出超时续证（2026-12-02）**。同一 Task `task-1543c9122d7f49d5acf99014fd8711d7` 的批次 `49252ffdd837441eb8d6895673dfa8f7` 和 Run `240ee718b4534e0f9ed860cc6e490e1c` 记录首次自动激活错误 `Application did not exit gracefully; runtime was retained.`，替换文件数为零。源码表明这条错误在已发出退出消息但 15 秒内进程仍未退出时返回。本次执行一次 `scripts/build_activate.ps1 -ArtifactRun 240ee718b4534e0f9ed860cc6e490e1c` 后激活，并核对已安装 EXE 的 SHA-256。超时根因未确认，可评估在该错误上附同 Run 的补切命令。首次失败与补切结果分别保留。

- **启动后的续证（2026-12-03）**。Task `collection-renderer-menu-visibility-dec02` 的 Run `c3c6299c92b645ef976f61d101aa34f1` 产品及 12 项测试通过。批次首次激活记录 `New application exited during startup: 0` 并恢复旧文件；同一 Run 的后续激活回执为 `activated`，运行文件哈希相符。首次退出的原因尚未确认。可在汇总回执中链接同一 Run 的最新激活状态，避免重复替换、重启或构建。

- **正常退出超时续证（2026-12-03）**。Task `icon-sphere-click-tooltip-dec03` 在批次 `efc9af45222149bb9d1ad844ab101135` 修订 0、Run `ac57565586a4413ea72b35fb352aca7b` 完成 Release 和 3 项定向测试。自动激活与首次补切均返回 `Application did not exit gracefully; runtime was retained.`，两次均未替换文件。旧宿主随后被观察为无响应。用户要求重试后，`scripts/build_activate.ps1 -ArtifactRun ac57565586a4413ea72b35fb352aca7b` 从另一个正在运行的宿主进程正常切换，核对了启动进程及 EXE 哈希，整个恢复复用了同一候选。旧进程无响应的原因待查。

- **正常退出超时续证（2026-12-04）**。Task `win10-menu-black-frame` 的批次 `00f77ca7e8be4f7192b2deb9e49a4b79`、Run `8a2d766fb96c4e9e931630985b836795` 成功编译并导出 Release 产物。自动激活返回 `Application did not exit gracefully; runtime was retained.`，替换文件数为零。原 PID `572` 已退出后，用 `scripts/build_activate.ps1 -ArtifactRun 8a2d766fb96c4e9e931630985b836795` 成功将新的宿主进程 `16868` 切换为 `5136`，核对了运行路径与 EXE 哈希。原超时原因待查，复用同一产物完成切换。

- **过渡候选的退出请求失败（2026-12-07）**。Task `start-menu-dock-drop` 的批次 `2be9564f51cf45bfa0dbbb43a8bb412b` 修订 0、Run `74408cac01614aaeb7b3537a6c0c89b2` 通过标准 Release 和 3 项定向测试，自动激活回执返回 `Graceful application exit request failed.`。本任务提交已核对的源码检查点 `8d9ab5028`；等待期间用户要求按实际桌面目录匹配，过渡候选由新需求替代，未单独补切。退出请求失败的原因待核实。若当前候选再遇到同一错误，先用保留产物执行同 Run 补切，无需重新构建。

### CF-035 共同 Run 的验收入口未提示按批次绑定

- **实测**：2026-11-18，Task `task-52a0430b03e04412805a1170dfe1fa6a` 在批次 `a036f2a9fe804d96880eb29a51112ea6` 修订 0 的 Run `866b5dc7e51647c48b1f2c738b036f31` 通过并激活。调用 `acceptance-start -CandidateRun` 返回 `Candidate requirements are missing or stale; do not infer manual acceptance.`，该成员的要求版本在 Task 与冻结计划均为 0。
- **源码确认**：`Start-RunAcceptance` 校验 Run 请求的单个任务归属，请求记录为同行 `task-40977fc85edd4847b361a242933a430d`。`Start-TaskAcceptance` 按共同批次成员校验其计划、修订与保存产物身份。
- **处理与下一步**：本轮用 `acceptance-start -Batch a036f2a9fe804d96880eb29a51112ea6 -Revision 0` 取得验收 `a3d21708dd10438aaaec822d365636d9`，复用原候选。建议遇到共同 Run 归属不匹配时，提示对应批次入口并保留现有成员和产物校验。
- **并行激活续证**：原验收登记后，Run `f0c23e6c26774d29b6a8375942befe66` 替换了本地运行文件。本批六份输入的快照哈希一致，四项离屏预览复核相同。该 Run 的批次成员只有其原任务。本轮关闭旧验收区间，在任务证据中独立记录当前 EXE 指纹及待观察步骤。
- **并行激活期间控制连接超时（2026-12-12）**。Task `task-665d3940489d46d89f1b167ca743f4e9` 批次 `57127eddef124ec8ae0a4d09d1cbd81f` 修订 0，Run `eea97afff0cb4365b687479ffe8711be` 验收时，`pair.ps1 -Only restore -To options` 报 `Connect` 超时及 `Primary Dock monitor is unavailable.`。同期 Run `c0e96bab793a4e56a46099329a661f8f` 替换了 EXE。核对两批 Hook 与 Creo 已加载文件的 SHA-256 一致，单独重试选项还原通过，未重编。验收 `d7a9441241834b1d86e56b4980579bff` 区分了两次运行。建议控制连接超时时提示当前激活状态和 Run，便于判断需补验的步骤。

### CF-036 Codex 跨对话等待返回通用错误

- **实测**：2026-11-19，Task `architecture-first-six-coordination`，批次 `ae006c2d60d146e0b697fc0ab11f5eca` 修订 0。六个 `create_thread` 均返回本地主机和对话 ID，协调器确认六个实现任务入批。用这些 ID 调用 `codex_app/wait_threads` 获取即时快照（0 ms）和有界等待（50,000 ms），两次均返回 `Mcp error: -32000: Codex app tool request failed`。同批单个 `read_thread` 和定向发送成功。
- **影响与处理**：统筹用工作区交接记录、协调器状态和原批次前台等待继续，增加了读取步骤。问题涉及 Codex 原生对话等待。本轮沿用一个共同候选，未为定位该错误新增构建。后续应由该入口返回失败阶段，便于区分不支持多目标、连接和单个对话身份问题。根因待核实。

### CF-037 旧需求修订随续修继承后阻塞冻结

- **实测（2026-11-30）**：Task `multi-tray-panels` 首轮 Run `8386033695ca423fb42fac8c09f8f672` 编译失败后进入续修批次 `68e91bbf67e84181a47c67cd73ddd4c3`。编辑修订 2 的 `ready-and-wait` 通过成员检查，冻结返回 `Requirements changed after planning; reopen and update the declared plan before execution.`。`status -FullResult` 显示本任务计划和当前需求均为 1，继承成员 `dock-monitor-edge-animation` 的 `repair-carried` 计划为 0，当前需求为 1。
- **处理与下一步**：错误缺少成员和修订信息，需额外查询才能识别责任方，交接记于 `df7e1478f89c4cf3acce288137e67e56`。责任成员重报修订 1 后，同一续修批次生成 Run `665a9293f0c249f8a54cc70e1acedeaf` 并通过。应在继承或冻结时列出受影响成员、计划和当前版本，保留原计划义务。
- **新增证据（2026-12-07）**。Task `task-7f39b05efb8044f2bd710be2c28ba036` 在批次 `c356812a1cc5497f9e89ad0a2901c749` 编辑修订 0 执行 `ready-and-wait` 时复现同一错误。该批次加入前次 Run `3583758b19c9402997dc92b3bcb996e8` 的本地化续修。完整状态显示本任务计划与需求均为 38，`start-menu-dock-drop` 修订 6 的继承计划需求为 0，当前为 1。冻结未生成 Run。交接 `7af03a5f7b3e47708c65e7ab604551ce` 已记录责任成员和两个修订号，待其重报原义务。

### CF-038 同批其他测试失败阻止登记实机反馈

- **已激活候选的历史失败反馈（2026-12-11）**。Task `context-submenu-slide-down` 的批次 `d0f428a4e3534a19861d514c5c9b4437` 修订 5、Run `cad4dadc913d4bb3bc58b07ac3e86745` 通过 Release 和 16 项定向检查。用户实测指出“背景没被裁切”。登记续修需求修订 3 后，`acceptance-record -AcceptanceOutcome failed` 绑定原候选时返回 `Candidate requirements are missing or stale; do not infer manual acceptance.`。在原批次的 issue `3b8028b10c474fe08f9a1f6753dead47` 保留反馈原话、候选和运行文件哈希。可评估让历史失败记录绑定捕获时的需求修订，同时保持当前修订的通过判定和运行文件校验。

- **证据（2026-12-01）**。`popup-occlusion-followup` 在批次 `5ebfe21922dc475c999ac3edc53242c0` 修订 3 的 Run `e100bff6b85f49288ddd383c8ab89e6e` 完成标准 Release、激活及本任务三项定向测试。`monitor-scope-checkboxes` 的 `localization_contract` 失败。用户回复「没问题了」，本地 `SnowDesktop.exe` 的 SHA-256 与该 Run 的激活回执一致。
- **源码与影响**。`Start-TaskAcceptance` 要求批次整体 `outcome=passed`，`Get-RunAcceptanceArtifact` 同样要求 Run 通过。本次由后继 Task `task-4b3aef2ccb8e48408ed7631663b85c9f` 用 `verify` 提交和 `.codex-probes/popup-occlusion-followup/manual-acceptance.json` 保存观察并绑定原候选，复用原构建及定向结果。
- **新增证据（2026-12-05）**。Task `task-32bb326a6b4742879dbfa2af953762df` 在批次 `6d3827d755fe47e9ad149153a1aee64e` 的 Run `5c3007e086a4436a9bdb8608132cba4f` 完成 Release 构建和激活，四项成员定向检查均通过。另一成员的本地化检查报未使用的 `app.settings.widgets_unsubscribe_and_uninstall`，整批失败。用户确认原滚轮问题已通过，同次激活的 EXE 哈希已核对。按当前源码的整批通过判据，未另启正式验收流程。反馈与文件身份保存在任务证据，源码和实测结论记录在 `96eaf0306`。
- **下一步**。评估已有稳定产物且成员计划通过时，能否独立登记该成员的人工观察。保留整批失败、逐项证据及发布门禁。

### CF-039 续修成员缺少本轮计划时返回属性错误

- **实测（2026-12-01）**。Task `status-bar-two-readings` 在首次 Run `ad7f2679ec004cca92dece8877b8f2c9` 冻结后，进入编辑批次 `d638c74cd1da4a93a80fd08b9a492eba` 修订 0 做预览夹具续修。同批另一成员已把失败批次 `347843e651154405889d6539d85f66ea` 关联到该编辑批次。本任务对失败批次修订 1 再调用 `repair`，返回 `The property 'editRevision' cannot be found on this object. Verify that the property exists and can be set.`。
- **源码与影响**。`scripts/build_manager.ps1` 的 `repair` 分支重开尚未标为主动续修的成员后，直接写该成员的 `testPlan.editRevision`，当前编辑登记尚未有自己的测试计划。原失败映射和继承需求已经存在。本次用现有修订认领并重报计划，保留首轮证据和一份共同续修构建。
- **下一步**。让已编辑且继承了同源失败的成员沿用当前修订，或在修改计划前明确提示该成员先声明计划。

### CF-040 产物已保存后激活时无法定位公共 Git 目录

- **实测（2026-12-02）**。Task `task-f9da87b6692f4b58970f56063e80ff21` 的批次 `644f53649881473c8921645353f82f78` 修订 0、Run `74d2e1e2021a406abcdb40ab1ae0a2c7` 记录 `productBuild.exitCode=0`、`artifact.publicationComplete=true`，随后以 `Candidate Git resource scope is unavailable.` 结束。激活回执为空，未记录定向测试。原始结果和产品日志保留在 `.build/collaboration/`。
- **源码和影响**。共享批次在运行测试前从原仓库重新读取已发布的产物和候选清单。`Get-CandidateStore` 在 Git 查询失败或未返回绝对路径时抛出同一错误，回执缺少可区分的退出码和 Git 诊断。在原检出目录手工执行同一 `git rev-parse` 成功，不能据此判定原进程的失败原因。
- **处理与下一步**。已保留 `9ba72cd6c` 的编译检查点和问题 `b35e3e8d1e924c9080dc08d010b87958`，与待交付 Dock 改动同批续修。建议回执带上失败阶段、根路径、Git 退出码和诊断，并区分产品已构建与激活失败，方便使用合规的候选恢复入口。
- **激活后、定向测试前再次发生（2026-12-04）**。Task `dock-stack-remove-render-dec04` 批次 `d5a3664128974797bd464dad85707c56` 修订 0、Run `472dfa2eeb934e9c9ef8f0369b4cfc82` 的产品构建和激活均成功，随后定向测试前以同一错误结束，两项测试没有结果。原始回执、编译检查点 `6cd300c3b` 和问题 `77703f7209d041c185fd339df7c49e95` 已保留，后续验证随新需求进入同一任务的续修批次。

- **前序失败核对（2026-12-26）**。Task `wind-native-zorder` 接手 `task-a6e8895d5bf04baea2d171a1f65a2d73` 的未提交路径。批次 `d6e84415a03e42fb89e18641ce8a4d0d`、Run `592cc09f596944039091cd93df78fa68` 的 `ready-and-wait` 回执同样只显示 `Candidate Git resource scope is unavailable.`，但此例产品退出码为 1，产品日志先记录 Workshop Manager 的 MSB3073、退出码 -1073741502。保留原件，随接手改动验证。建议回执区分前序产品错误和收尾 Git 查询错误，保留两者的发生顺序。

### CF-041 已冻结候选激活时覆盖较新的内置组件验证文件

- **实测（2026-12-02）**。Task `compact-dock-media-gaps` 的组件批次 `3d151401c17a4ab9974246e09930312a` 已检查并提交 `2bc7342fb`。本地 Release Run `bacbc05f25a54bb4a9fbcca1fb13c641` 手动同步了标题区域为 84 个逻辑像素的内置媒体脚本。Run `d06eebea21ea43458200831e8fcb8ce3` 在 23:19 冻结、23:29 激活，恢复了提交 `66552322f` 的 96 像素脚本。激活备份中的文件 SHA-256 与 84 像素版一致，激活后读取的运行文件与 96 像素版一致。
- **源码和影响**。激活按候选捕获时间与上次激活高水位比较，再按候选清单替换运行文件。组件验证手动同步发生在两次激活之间，没有进入该候选及激活回执。用户需要重新观察组件，交付方需要再次核对并同步目标文件。
- **当前处理与后续**。Task `dock-runtime-sync-regression` 使用已验证 Release、输出租约及精确包路径恢复 84 像素脚本并核对哈希，复用既有构建。可以为已验证的内置组件同步记录文件哈希与来源时间，在后续候选将覆盖它时明确提示并保留核对证据。

### CF-042 续修成员通过验证后缺少 Git 检查点

- 2026-12-15，titlefade1215 在续修批次 37d2c763bc43451781347ba908baf169 修订 1（Run fa6841e55855414c9e3df9314d5dc464 通过）执行 commit 同样报 `This frozen registration predates Git checkpoints; begin/claim reviewed changes in a new editing window.`。文件未变，改用首批 39ebafa43bf34d26a2370669d7e7002e 修订 0 的 commit 成功保存 465af64cc，未重编。建议错误提示列出可复用的原检查点。

- **实测（2026-12-03）**。Task `icon-sphere-glass-rear-dec03` 将原样源码和定向计划带入第三次共同候选。批次 `fde8eebd3272465885e34eafdf0e2a0e` 修订 4、Run `0b10b47a8634499b920c1d934fb83a29` 的 Release 已激活，15 项检查通过。对原认领路径执行 `commit` 返回 `This frozen registration predates Git checkpoints; begin/claim reviewed changes in a new editing window.`
- **源码和影响**。批次回执中该成员缺少 `commitIdentity`，同批负责窗口助手续修的成员有该字段。`Assert-CommitIdentity` 拒绝从原冻结登记保存 Git 提交。按提示在批次 `5ba0feecf0e6457e80cff7f8fec0019f` 开启仅提交的编辑窗口并重新认领。复用原 Run，不追加构建和测试。
- **后续**。核对继承认领且无源码修改的续修成员进入就绪时是否能生成检查点，保持提交时的文件内容校验和路径归属保护。

### CF-043 切换候选时追踪等待失去已保存结果

- **实测（2026-12-04）**。Task `task-7fc3432819c4461da8a09ff2a64a6f23` 的批次 `0bca09a0792b400680ec0e5f8de28fe3` 修订 0、Run `750f988459be4b93b48bba20130546df` 激活期间，`profile.ps1 wait -TargetProcessId 41572 -Session 2d642305bbb749c7b8c1d83ab50413d9 -Generation 2 -NoAnalyze` 返回 `The operation has timed out.`。旧宿主退出前在托管诊断目录正常保存了 84.128 秒追踪。按 Session 找到 `session.json` 和 `trace.pftrace` 后，核对完成状态、宿主 PID、二进制与追踪哈希，复用该文件完成分析。
- **源码与影响**。`Wait-Capture` 在原宿主的命名管道查询终态。传输超时会在复制输出前结束等待，回执缺少已有诊断目录的定位提示。本次先误判未保存并提出重录，原追踪找回后停止重录。构建、激活和原有测试结果均可继续使用。
- **后续**。考虑在原宿主不可达时按 Session 和已绑定的宿主身份检查托管清单，返回经过校验的完成文件，或明确区分缓存尚未完成与等待连接中断。

### CF-044 共用本地化检查捕获独立组件中间态

- **实测（2026-12-05）**。Magpie 预览 Task `task-854985353cdc4aa4a39771f02004cd73` 的批次 `6ba4ebeefcff453e8643745eb0297d43`、Run `2d5c2e6cecb84ebd84e981ab6b4ec689` 于 12:59:26 UTC 捕获。Release 构建激活成功，`localization_contract` 仅报独立游戏封面轮播包的 30 条缺键。日志首条是 `locale de-DE missing referenced key lua_widget.game_cover_carousel.arrangement_folder`。轮播 Task `game-cover-carousel-folder-stack` 的提交 `b640d295b` 于 13:05:35 UTC 完成，含 10 种语言的三个所需键和更新后的菜单引用。
- **影响和处理**。保留首轮失败。续修调查重复核对了包路径归属、提交时间与已补齐的语言键。后续直接复用因预览源码改动而提交的共同续修 `0e9b392ccf3449b181089e5362431cd1` 检查本地化，无额外编译或单独重提。
- **后续**。评估按独立组件的已提交版本执行宿主批次的全局包检查，并保留独立组件任务读取自身工作版本的入口。比较结果时标记包来源和快照身份。

### CF-045 历史任务累积后阻断新任务登记

- **实测（2026-12-06）**。Task `boot-animation-latency-audit-20261206` 的 `task-open` 退出 1，原始错误为 `Task ledger is full; archive through a reviewed migration. No task was removed.`。本检出账本有 2,000 条任务，其中 1,786 条已完成，27 条已取消。登记失败使任务无法上报进展或认领共享文件。暂用忽略目录里的修订脚本按协调器原有事务登记，随后用常规 CLI 认领批次 `1ce2f4ff08c94388a0d9a7dc1555718b` 修订 0。
- **处理与验证**。移除登记的条数检查和普通状态写入、候选捕获的 6 MiB 检查。临时隔离验证中，`task-open` 和 `task-new` 共保存 2,002 条任务及 7,649,037 字节状态。候选捕获使用替代的源码快照准备和生产状态事务，成功发布 7,650,272 字节状态。两个阶段均保留历史任务及待消费事件。没有为本项启动产品构建。
- **DSH 故障续证（2026-12-08）**。任务 `dsh-eab3e2099b54c14ea253a10c` 的会话日志记录 8 次 `Error: Coordinator metadata exceeds byte budget`，首次调用已失败。`16e233f5e` 移除了写侧限制，DSH 适配器仍在工具前置检查读取整份状态并拒绝超过 6 MiB 的文件。故障时的文件快照未留存。任务 `collaboration-ledger-auto-archive-20261208` 在隔离快照用生产登记入口归档 1,675 条已关闭记录，在线文件由 4,999,529 降至 3,775,615 字节。Node `stateAt` 中位数由 14.89 降至 11.17 ms，PowerShell 单次 JSON 解析中位数由 201.67 降至 100.68 ms。已验证历史查询、续办、重试、归档读取完整性和写入失败保留原记录。6,500,000 字节夹具经新任务登记后重新通过 DSH 读侧检查。验收记录、未消费消息和历史所有权留在在线账本。证据在 `.codex-probes/collaboration-ledger-auto-archive-20261208/`，桌面 Host 实机加载待验。
- **归档窗口续证（2026-12-08）**。Task `audit-1020-report` 从 `29d70f159` 检出的生产 `Archive-ClosedTaskLedger` 和 DSH `stateAt` 上运行隔离对照。两组输入均有 320 条任务、6,420,000 字节，最近 200 条均已关闭。较早窗口有 63 条已关闭任务时跳过归档，文件大小不变，DSH 继续返回 `Coordinator metadata exceeds byte budget`。较早窗口有 64 条时归档 64 条，文件缩至 6,191,712 字节，DSH 恢复读取。脚本与结果在 `.codex-probes/audit-1020-report/`。本检出调查时在线账本为 2,915,644 字节，CLI 登记正常。待协调归档触发条件和 DSH 读取预算，并向看板报告归档跳过或失败原因。
- **续修验证（2026-12-08）**。Task `task-46bbd71423a44ae99fef28a9ef52487f` 用生产登记入口归档较早窗口内的 63 条任务，且可以取回归档全文。9,000,000 字节且无可归档任务的夹具继续登记，DSH 能读取，看板报告等待原因。模拟归档路径写入失败时保留在线记录，登记和读取均成功，看板报告写入失败。直接关闭较早任务也能触发归档。脚本和日志在 `.codex-probes/task-46bbd71423a44ae99fef28a9ef52487f/`，下一步核对 DSH Host 实际加载 0.2.31。

### CF-046 验收反馈中的右尖括号触发批处理重定向

- **实测（2026-12-08）**。Task `task-0f25259fc89f4115b9a03f7cec0c2ee8` 通过 PowerShell 调用 `scripts/build.bat acceptance-record`，为已通过的批次 `040cbcae67a34783b39f9c533f9d2ea4` 修订 0、Run `c124cd91be624a76aff173a4c2de5c52` 补录反馈。带 `>` 的引号内 `-Reference` 值触发了重定向，命令退出 1，报告 `A positional parameter cannot be found that accepts argument`。工作区多出空文件 `-Notes`，已移入本任务忽略目录留证。
- **源码与影响**。批处理的协作分支把原始参数以 `%*` 转交 PowerShell。此次失败增加了一次登记重试和一次临时文件整理。用文字改述箭头后，验收 `4ed969eac790401ea3325634ae1cfa65` 登记成功，无需追加构建。
- **后续**。检查带元字符的自由文本能否通过批处理入口逐字传递。覆盖 `acceptance-record` 的 `Reference`、`Notes` 和任务进展，检查生成结果和工作区有无意外重定向。

### CF-047 候选槽切换后无法续读已完成批次

- **实测（2026-12-15）**。Task `win10-host-repair-1215` 的共同 Run `22b8cfa0dede4cdcbc28bee074981bee` 已通过。续接 `scripts/build.bat wait win10-host-repair-1215 -Batch f01b70748e584909bb345757421190b8 -Revision 0` 退出 1，返回 `Verification candidate slot changed; use a matching new baseline.`。同参数的 `status` 返回原批次 `passed` 和退出码 0，此时 Run `1bd1354b61e547959e1ac9fd15337f7d` 正在构建。
- **影响与处理**。额外查询了批次状态、归档回执和激活记录。核对原批次 7 项测试通过、前后两份冻结清单中本任务 8 个文件内容一致，按原检查点提交 `159febbd1`，未重复构建或测试。
- **后续**。检查只读等待取回终态的路径。已有批次结果时优先返回归档判定和原件路径，单独标明当前候选是否匹配。实际执行补验时保留候选槽身份校验。

### CF-048 激活启动进程退出码为零时回退，运行映像与安装文件分离

- **实测（2026-12-21）**。Task `native-widget-menu`，批次 `29b6c42aceab404bb00ceaf0f066c7f0`，Run `5dbebd64d7dd4bd7af2762c6c0caacc4`，`scripts/build.bat ready-and-wait` 返回 15 项通过，首次激活报 `restored-after-failure`、`New application exited during startup: 0`。宿主日志显示 PID 30276 启动，命令行带 `--wait-for-pid=35356`，控制客户端识别到映像为激活备份中的 `SnowDesktop.exe.failed`，拒绝 IPC。未确认进程交接的触发方。
- **影响与处理**。首次回执留存任务目录。复用同一 Run 执行 `scripts/build_activate.ps1 -ArtifactRun 5dbebd64d7dd4bd7af2762c6c0caacc4`，正常退出 PID 30276，补切成功，PID 40904、安装哈希和 IPC 已核对，无重复编译。
- **后续**。激活器在启动进程早退时应核对控制端实际映像和交接状态，避免将仍在运行的映像移到回退目录。

### CF-049 WindowsApps PowerShell 7 别名启动失败后回退 PS5.1 缺少 [ulong]

- **实测（2026-12-25）**。Task `native-widget-win10-show-desktop` 的首次批次 `0b9e0684ad2041b48da50a29b20e6e59` 修订 0、Run `634674a9538640c295242a20e3d7aaad` 在 `ready-and-wait` 预检阶段失败。`build_entry.ps1` 从 `where pwsh.exe` 选中 Store 版别名 `C:\Users\guoyunzhe\AppData\Local\Microsoft\WindowsApps\pwsh.exe`，原生 `CreateProcess` 报“系统无法访问此文件”；随后回退 Windows PowerShell 5.1，在队列阶段报 `找不到类型 [ulong]`。将 `SNOWDESKTOP_ENTRY_POWERSHELL` 固定为同一包的真实路径 `C:\Program Files\WindowsApps\Microsoft.PowerShell_7.7.1.0_x64__8wekyb3d8bbwe\pwsh.exe` 后恢复成功：批次 `2a88ca02c7d74f9eab220ee4a2ee308c` 的标准 Release 构建与激活通过。启动证据：`.build/collaboration/runs/634674a9538640c295242a20e3d7aaad.stdout.log.startup-1.json`；失败回执：`.build/collaboration/runs/634674a9538640c295242a20e3d7aaad.json`。
- **影响**。标准入口首次构建在开始前失败并消耗一次批次登记和恢复；回执只显示回退后 5.1 的 `[ulong]` 异常，未指出 PowerShell 选择问题，需要手动诊断并固定环境变量。首次尝试没有产生构建或测试结果。
- **下一步**。`powershell_runtime.bat`/`build_entry.ps1` 在选择 PowerShell 7 后验证真实可执行路径或探测 Store 包路径；若必须回退 5.1，应明确报告不兼容语法或避开仅 PowerShell 7 支持的类型。状态：已确认，待处理。
