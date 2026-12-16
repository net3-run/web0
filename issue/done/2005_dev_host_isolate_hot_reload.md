# 2005 --dev 模式主脚本 isolate 亚 50ms 热重启（保留预热内核与 GPU）

目标包: `embed/client/host`, `embed/client`, `crate/tool/cli`
目标文件: `embed/client/host/runtime.h`, `embed/client/host/runtime.cc`, `embed/client/host/host_thread.cc`, `embed/client/window_mgr.cc`, `embed/client/browser_main_parts.cc`, `crate/tool/cli/src/cmd/dev.rs`
前置依赖: 1808, 2001

## 一、闭环目标

发挥单进程多线程架构相比 Electron 多进程树的开发体验优势：`--dev` 下改 `main.js`、权限规则或窗口形态时不重启整个 Chromium 进程（省去渲染器预热、GPU/Metal 初始化与进程拉起），只原子重置 `Web0Host` isolate、策略表与业务窗口，实现亚 50ms 主脚本热重启。监听与客户端拉起放在 1407 的 `web0 dev`（`crate/tool/cli/src/cmd/dev.rs`）；`crate/dev/cdp` 只有 `eval`/`screenshot`/`run`，不是开发服务器。

## 二、核心设计与规范要求

1. **可重置的主脚本运行时（仅 `--dev` 编译）**
   - `Runtime` 增加 `ReloadHostScript()`：先向旧 isolate 取消在途定时器与异步调用（1808 已把 `timeout_timer_li_`/`interval_timer_li_` 合并为一张 `timer_li_`，`runtime.h:111-126`）、关闭业务窗口、清空 `plugin_li_`/`plugin_allow_li_`/`plugin_wait_li_`、`AppEvents::ClearSink()`（`lifecycle.cc:39`）；再 `holder_.reset()` 销毁旧 `gin::IsolateHolder`（渲染线程的 `gin::V8Initializer` 与 GPU 线程保留）；最后按 `Runtime::Start` 现行路径重建 isolate、`PluginContext` 与 `ModuleLoader`（2001 的 V8 snapshot 方案已在其实现记录中判定不可行并放弃，重建走 `kNormal` + 1901 模块 code cache），重新执行 `main.js`。授予表不在 `Runtime`：`grant_table` 属 window_mgr（`GrantReset`，`window_mgr.cc:116`），是否纳入热重启在 window_mgr 侧决定。
   - 复用 `Runtime::Start`/`Runtime::Stop` 的现有清理顺序，不复制第二套销毁逻辑；`g_runtime`、`alive_`、`isolate_atomic_` 在一次重置里成对切换。
   - `--dev` 是构建期开关（GN arg 或 `WEB0_DEV`），生产构建不编译监听与热重启路径，不用运行时布尔兜底。
2. **`web0 dev` 的文件监听**
   - `crate/tool/cli/src/cmd/dev.rs` 监听 `main.js` 与 `ui/`：仅 `ui/` 变更走 CDP 页面快速重载；`main.js` 变更向客户端发送热重启指令——触发通道定为 stdin 行协议（`WEB0_DEV` 构建独占：客户端后台线程读 stdin，`reload` 行投 UI/host 线程调 `ReloadHostScript`；客户端今天没有任何入站监听，CDP 通道要等 1501 且到不了 host isolate，本地 socket 留作需要同步回执时的升级），并打印毫秒级耗时与异常堆栈。
   - 不新增第二套文件监听实现；插件 `src/` 与 `Cargo.toml` 的增量重编仍走 `script/lib/pluginWatch.js` 现有的 watcher，`web0 dev` 只做客户端编排。
3. **无残留**
   - 重置前后 `v8::Global`、未决 Promise、`AppEventSink`、插件 `Context` 回调必须成对释放；连续热重启 20 次内存增长受控。

## 三、测试

- `--dev` 集成测试连续修改 `main.js`（窗口标题、权限白名单、初始形态）触发 10 次热重启，验证新配置即时生效、旧定时器/旧事件不残留、单次 <50ms（不含页面重渲染）。夹具不等 1407：spawn dev 构建客户端（stdin piped，stdout 读 `host:` 就绪行）→ 改写 `main.js` → stdin 写 `reload` → 计时到新就绪事件；驱动器用独立脚本或 `crate/dev/cdp` 的 example，不要建在 `web0-cdp --app` 上（`launch.rs` 的 `--remote-debugging-port` 客户端现在不认，1501 未落地，15 秒超时是必然）。
- 生产构建用 `gn args`/编译产物检查确认无 `ReloadHostScript` 与 watcher 符号。

## 四、相对参考路径

- `embed/client/host/runtime.cc`
- `embed/client/host/host_thread.cc`
- `embed/client/window_mgr.cc`
- `embed/client/browser_main_parts.cc`
- `issue/todo/1407_web0_cli.md`
- `script/lib/pluginWatch.js`

## 五、验收标准与执行命令

- `--dev` 下 `main.js` 变更不重启 Chromium 进程即可完成热重载，单次 <50ms；`ReloadHostScript` 只调一次 `Runtime::Stop` 的清理序列。
- 生产构建无热重启与监听代码。
- 执行 `./test.sh` 与 `./sh/clippy.sh`，均 0 失败；`cargo test -p web0_cli` 等 1407 交付 CLI 包后补充。

### 甄别记录（2026-12-13 第二轮，拆卡裁定）

- 成员表已按 1808 现状改写（`timer_li_` 单表、`grant_table` 归 window_mgr）；「按 2001 的快照重建」作废，2001 实现记录已判定快照不可行，重建走 `Runtime::Start`（`kNormal`）+ 1901 code cache。
- 触发通道定案：stdin 行协议（`reload`），`WEB0_DEV` 编译期开关照 `web0_devtools` 的 GN arg + buildflag 模式（`web0_flag.gni`/`embed/BUILD.gn:618-626` 样板）。客户端现状无任何入站通道（socket/pipe/stdin 监听零命中），`--test` 是单向 stdout；编排者天然持有子进程 stdio，stdin 面积最小。本地 socket 仅在需要同步「重启完成」回执时升级。
- 拆卡结论：客户端侧三件事（`web0_dev` 开关 + `ReloadHostScript` + stdin 触发与夹具）本机可做可验，本卡保留并按此范围认领；文件监听、`web0 dev` 命令、`ui/` 变更 CDP 重载全部归 1407（`crate/tool/cli` 目录尚不存在）。Runtime::Start/Stop 本就是成对可重入的一套（`started_` 门闩 `runtime.cc:131/:217`），复用不复制。

### 甄别记录（2026-12-13）

分类 B（功能目标成立，但“`web0 dev` 在 `crate/dev/cdp`”不成立，且依赖 2001 与 1808）。

- 前提核对：`embed/client/config.cc`、`main.cc`、`runtime.cc` 无 `--dev`、`ReloadHostScript`、watcher；`Runtime::~Runtime` 只 `holder_.reset()`。`crate/dev/cdp/src/main.rs` 的用法只有 `eval`、`screenshot`、`run`，没有 `dev`；`1407` 明确把 `web0 dev` 放在 `crate/tool/cli/src/cmd/dev.rs`，并复用 `web0_cdp` 的 launch/spec/compare。
- 已修：目标包从 `crate/dev/cdp` 改为 `crate/tool/cli`，目标文件改到 `crate/tool/cli/src/cmd/dev.rs`；补 `前置依赖 2001`（复用快照）；明确 `--dev` 是编译期开关，删掉运行时兜底。
- 排序：2001（快照）→ 1808（`runtime.cc` 拆分与容器收敛）→ 本卡。若 1808 先改完 `Runtime` 的成员表，本卡的清理序列按新成员重写。
- 与 P18/P19 重叠：1808 拆 `runtime.cc` 已改本卡的热重启路径；原 P19 的 `host_service` 状态机迁 Rust 已撤销，本卡不重复容器改造。
- 结论：保留但改写，B 类。
- **本机阻塞点（2026-12-13）**：依赖 2001 的快照结论（isolate 重建方式）与 1808 的 `Runtime` 成员收口；两者已归档，但 `--dev` 编译期开关、`web0 dev` 与 CDP 重载编排仍未落地，缺可跑的验收夹具，亚 50ms 无法在本机复现。

### 实现记录（2026-12-16，三轮审查后修订）

拆卡范围内三件事落地并按三轮审查裁定收口：`web0_dev` 编译期开关、`Runtime::PrecheckReload` + `Runtime::Rebuild`、stdin 行协议触发与验收夹具。文件监听、`web0 dev` 命令、`ui/` 变更 CDP 重载仍归 1407。

- **开关形态**：特性表加 `dev`（TIER_CORE，无上游参数，不进预设，负责卡 2005），`bun script/gnGen.js --gen` 生成 `web0_dev`（embed/web0.gni）与 `WEB0_DEV`（embed/web0_flag.gni → web0_buildflags.h）。`dev` 进 `script/lib/gnArg.js` 的 `SKIP_LI`（理由同 `macos-private-api`：引擎二进制不变，不进构建键哈希），`--features preset-full,jit,dev` 与默认构建同一构建键 `9b9d4e316b28`、同一 out 目录，增量切换；`script/build_key_vector.json` 两条钉死向量：`preset-standard,jit,dev` ≡ `preset-standard,jit`（x86_64-linux）与 `preset-full,jit,dev` ≡ `preset-full,jit`（aarch64-apple-darwin，`9b9d4e316b28`），`script/gnGen.test.js` 23 例全过。
- **预检即停旧 run（裁定 1）**：`Runtime::PrecheckReload` 在旧 isolate 上取消打断、进 Context（见下）、对 `loader_->Precheck` 纯编译新入口；编译失败：`reload refused` 行经 `Say` 发出（`--test` 下进 stdout，其余走 `LOG(ERROR)`），旧 run 继续。编译成功：离开 isolate/handle scope 后就地 `Stop()` + `holder_.reset()`（清理序列只走这一次），再回答 `done(true)`。host→UI 的服务调用（`PostToUi`、插件宿主服务）与预检通知投同一条 UI 默认序列，FIFO：旧 run 发出的每个调用都排在预检通知之前到达 UI，drain、交接、重建期间不可能再出现旧 run 的调用——不需要代次、调用者标记或 UI 侧门控。`Runtime::Rebuild`（原 `ReloadHostScript`，名字按实改）：不再 `Stop`/`holder_.reset`，只复位 `terminate_requested_`/`done_`、换入新 `on_done_`、新 `alive_`，然后 `Start()`。`HostThread::ReloadHostScript` 里的 `InterruptScript()` 删掉（旧 run 已停）。
- **预检编译要进 Context（本机发现的真 bug）**：V8 161 的 `ScriptCompiler::CompileModule` → `EnterV8NoScriptScope` → `CallDepthScope` 对传入的当前 context 无空检查（`v8/src/api/api-inl.h:158`，`*Utils::OpenDirectHandle(*context)`），而 `CompileUnboundInternal` 传的是 `GetCurrentContext()`。旧 run 在 `RunEntry` 的 `Context::Scope` 弹出后 isolate 没有当前 context，预检编译（不在任何 Context 里）在此空引用 SIGSEGV，四种夹具/探针 100% 复现（崩溃栈顶 `CompileUnboundInternal`，`ldr x8, [x9]`，x9=0）。修法：`PrecheckReload` 编译前 `v8::Context::Scope context_scope(context)`，与首启 `RunEntry` 的编译一致。旧实现（暂存版）同样缺这句，只是此前未在当前引擎状态下跑到。
- **UI 状态机（裁定 2）**：`reloading_`/`reload_handed_` 两布尔换成 `enum class ReloadPhase { kNone, kPrecheck, kDrain, kHanded }`，转移全部事件驱动：`ReloadHostOnUi` 只在 kNone 受理（Interrupt + 预检）；`OnReloadPrecheckedOnUi` 只认 kPrecheck，`!ok` 回 kNone 并补一次 `MaybeExitOnIdle()`（预检期间关掉末窗或放掉保活的空闲退出此前被压住），`ok` 进 kDrain（释放 `kScript` 保活、作废 `new_window_li_`、有窗 `CloseAll()` 无窗直接交接）；`AllWindowsClosed` 只在 kDrain 交接（→kHanded，不投 `window_all_closed`），kPrecheck 走正常路径（拒收时旧 run 的末窗是它自己的 `window_all_closed`），kNone/kHanded 正常路径；`kScript` 保活只在进入 kDrain 时释放一次，`ReloadHandoffOnUi` 不再释放（旧 run 已在预检处停止，不可能有迟到调用）；`HostDoneOnUi` `!ok` 无条件 `BeginExit(1, /*ask=*/false)`（1601 语义不因 reload 改变），`ok` 在 kPrecheck/kDrain 忽略（作答的是正被替换的旧 run）、kHanded/kNone 回 kNone 并 `MaybeExitOnIdle()`；`OnReloadDoneOnUi` kHanded→kNone，不调 `MaybeExitOnIdle`（与首启一致：顶层 await 不回答又无窗的 run 不触发退出）；`MaybeExitOnIdle` 非 kNone 一律压住；退出/停机路径（`BeginExit` 置 `quitting_` 处、`StopHostOnce`）复位 kNone，不只靠 `AllWindowsClosed` 的分支。
- **ResetPolicyForReload（裁定 3）**：声明与定义整段包进 `#if BUILDFLAG(WEB0_DEV)`；落点从 UI 的预检回调挪到 host 线程重建路径（`Rebuild` 内、`Start` 前——旧 run 已 Stop、新 run 未启动的空档，这才让「no run can call them」成立）；基线规则表抽成 `BaselineRuleLi()` 与 `LoadConfig` 共用（`PublishPolicy` 顺带收拢发布段），`!built` 不可达分支去掉；config.h 注释改为 host 线程语义。
- **ModuleLoader（裁定 6）**：`Load` 与 `Precheck` 重复的「读文件→取缓存→编译→回写缓存」段抽成私有 `CompileSiteModule`；`Load` 只多查/写内存表一步，`Precheck` 多一条来源校验。
- **dev_reload（裁定 5）**：去 iostream，POSIX `read(STDIN_FILENO, …)` 循环 + 手工按行切分（协议一词 `reload`，行尾 `\r` 去掉），detached 线程阻塞在 read 上，无任何用户态静态对象可碰；EOF 只结束读线程。
- **停机作答（裁定 7）**：`HostThread` 的 `stopped_` 命中时不再静默丢 `done`/`on_reloaded`：`PrecheckHostScript` 答 `done(false)`，`ReloadHostScript`/`ReloadOnThread` 必跑 `on_reloaded()`；UI 侧 weak 守卫与 `!host_` 判断接住停机语义。
- **文字订正（裁定 8）**：runtime.cc 注释照实写——「旧 run 从打断点恢复」只在被打断时 JS 没在执行才成立，正在执行时栈已被 terminate 掀掉，拒收后留下的是顶层已死、定时器与事件回调还在跑的 run；`reload refused` 行只在 `--test` 进 stdout、其余走 `LOG(ERROR)`（代码即如此，注释与记录写明）。调试 `fprintf`（runtime.cc `[2005a]`–`[2005f]`、browser_main_parts.cc `[2005g/h/i]`）全删。
- **夹具**：`test/client/`（文件名不带 `test` 后缀，`bun test` 不扫）——spawn/行切分/行等待/收尾阶梯/rss 样板抽到共享模块 `client_proc.mjs`；stderr 单独缓冲只作诊断，不与 stdout 行缓冲混排（mem_nowin 原来无人消费 stderr 管道会写满卡死，同样处理）；四个夹具各用独立站点目录，reload/mem/bad_entry 补 `index.html`（原夹具窗口加载的是错误页，数字不可复现）；`reload_fixture.mjs` 每轮 tick 带轮次 nonce，旧 tick 由 nonce 结构识别（原 A↔B 标题判据靠时序，新 run 的 `open()` 一慢就假失败），`function`/`var` 改 `const` 箭头函数；`bad_entry_fixture.mjs` 改事件驱动——`refused()` 之后直接等一条新的 `tick:A`（行等待只命中之后到达的行），删 300ms 盲睡与全量计数；收尾阶梯（osascript → SIGTERM → SIGKILL）保留。
- **结构断言（裁定第 4 步）**：旧 run 停机在测试模式下打出 1901 的 module cache 统计行（`Stop` 内 `Say(Summary())`），该行之后不得再出现旧 tick（结构性：Stop 清掉定时器，负载无关）；`reload` 发出到该行之间旧 tick 至多一条（fallback：预检任务里取消打断、编译、停旧 run 在同一跳完成，能迟到的只有管道里的在途行）。优先做法（页面在 close 回调拖住 drain）不可行：drain 的 `CloseAll()` 走 `Window::Close` → `[NSWindow close]`，不经过 `windowShouldClose:` 的页面询问（那只有 close box/菜单走），页面无法把关闭拖住——README 原句「一条页面卡住关闭就不再有 reload」与实现不符，已订正。依据全文写在夹具头注释。
- **计时**（夹具只记录不断言，2104 教训）：本轮全程机器高负载（load 30–110），reload_fixture 10 轮全过，稳态轮次 23–53 ms、负载峰段 294–310 ms（p50 294）；数字与 12-13 的空载 p50 6 ms 不可直接比较，机器安静时的量级见 12-13 记录。功能断言全部通过：每轮 0 条 stale tick、无带旧 nonce 的 tick 回来、`name`/`allow` 按首启重来、新窗口标题即时生效。
- **内存**（20 轮 RSS，负载下记录）：无窗口脚本 `+368 KB` 后完全平坦（isolate/上下文/表零残留）；带窗口场景 `+48.6 MB`（其中首次重载 ~42 MB 跳变），归页面缓存与渲染器页加载（浏览器常态），非运行时泄漏；与 12-13 记录同形态。
- **生产验证**（llvm-nm，系统 nm 读不了 LLVM24 目标文件）：`web0_dev=false` 重建后，`runtime.o`/`host_thread.o`/`module_loader.o`/`browser_main_parts.o`/`config.o`（`obj/web0/host_runtime/` 与 `obj/web0/web0_client/` 两处）对全部 dev 符号（Rebuild/PrecheckReload/PrecheckHostScript/InterruptScript/ReloadHostScript/ReloadOnThread/PrecheckOnThread/ReloadHostOnUi/OnReloadPrecheckedOnUi/ReloadHandoffOnUi/OnReloadDoneOnUi/ResetPolicyForReload）零定义零引用；`dev_reload.o` 只导出 `#else` 空桩 `StartDevReloadListener`（链接期 GC），调用点零引用；`BUILDFLAG_INTERNAL_WEB0_DEV() (0)`；生产客户端 `--test` 冒烟：正常跑、往 stdin 写 `reload` 行并关闭 stdin，tick 照常、无任何 reload 输出、不退出。
- **测试**：`./test.sh` 结果见本轮记录；`bun script/gnGen.test.js` 23 例全过（含新钉向量）；`bun tool/issuePlanCheck.js`、`bun tool/issueRefCheck.js`、`bun tool/featureMatrixCheck.js` 三校验过。
- **已知边界**：直接 exec 拉起的客户端收不到外部 `osascript … quit`（旧构建同样，非本卡回归），夹具按纪律先 osascript 再 SIGTERM 兜底。dev 构建直接从终端拉起时，读循环会消费终端的输入（键入的行进不了 shell）。预检只编译入口本体：静态 import 的模块与求值期错误在新 run 首个 `Done(false)` 才暴露，此时走失败退出（`BeginExit(1)`，与首启语义一致）。drain 等全部窗口关闭（客户端直关，不问页面）；预检与重建之间的第二条 `reload` 丢弃；退出/停机期间的 reload 丢弃。

### 终审修订（2026-12-16）

- **「拒收路径迟到的 `Done(false)` 把客户端带进 `exit(1)`」实测不成立，按实测收口**。复现夹具（见下）在改动前的构建上两场景全部通过，客户端不退。实测机制与预想路径的差异：
  - V8 161 的终止异常**不可被 JS 捕获**（`isolate.cc` `UnwindAndFindHandler`：「Special handling of termination exceptions, uncatchable by JavaScript」）：它越过 async 模块体的隐式 catch 直接展开到最外层 TryCatch，入口 promise **从未被 reject**，`on_err` 永不入队，`Done` 不再被调用，`HostDoneOnUi(false)` → `BeginExit(1)` 的路径不存在。被打断的顶层 await 就地废弃（`ready` 行永不出、微任务队列不再有它的反应），定时器与事件回调照常跑——与原记录「顶层已死、定时器与事件回调还在跑的 run」一致。
  - 预检任务运行时 `Isolate::IsExecutionTerminating()` **恒为假**（临时日志实测 `term=1 terminating=0`：哨兵在展开途中已被消费），原 `CancelTerminateExecution` 分支不可达，已删；且 `i::Isolate::CancelTerminateExecution`（`isolate.cc:2606`）只清 pending 哨兵、不清栈守卫上已武装的 TERMINATE_EXECUTION 请求，对「打断落在空闲期」本就无效。
  - 裁定的「取消 terminate 之后、清标志之前排空一次微任务」**不采纳**：终止路径下微任务队列没有可排的东西（无反应作业）；而排空会把旧 run 挂起的入口 continuation 提前跑掉，continuation 若真报错，`Done(false)` 会被仍为真的标志吞掉——1601 的失败退出反而丢失。
  - 实测出的真实残留：打断落在空闲期（run 在两个任务之间）时，已武装的 terminate 请求把旧 run 的下一个 JS 入口撕掉一次，`CallWith`/`DeliverAppEvent` 的 try_catch 把哨兵当未捕获错误上报（`TextOf` 出一行 `host: null`）。修法：两处上报前查 `try_catch.CanContinue()`（终止异常为假）不再上报；V8 无公开 API 解除武装，被撕掉的这一次回调保留，拒收语义不变。`PrecheckReload` 注释按实测机制改写（`runtime.cc`）。
  - 拒收路径的 `terminate_requested_.store(false)` 照裁定保留：它仍是 `keepAlive`、`exit`、`new_window`、`loadPlugin` 的调用门。
- **新夹具** `test/client/interrupt_entry_fixture.mjs`（文件名不带 `test`，`bun test` 不扫）：旧 run 入口 `await null` 后忙循环约 3 秒，50ms `tick:A`，开一个窗口；夹具在忙循环期间写坏入口发 `reload`，断言出现 `reload refused`、之后事件驱动地等到新的 `tick:A`、客户端不退出，修好再 reload 到新 run 的 `ready:B`；同一夹具再跑忙循环期间发好入口：预检通过后旧 run 的 tick 不再回来（module cache 统计行与 `ready:B` 之后不得再有 `tick:A`），新 run 就绪。复用 `client_proc.mjs`，收尾阶梯保留。
- **钉死向量补齐**：`script/build_key_vector.json` 补 x86_64-unknown-linux-gnu 的 `preset-standard,jit,dev` ≡ `preset-standard,jit`（`ec03a0a8851d`），与既有的 aarch64-apple-darwin `preset-full,jit,dev` ≡ `preset-full,jit`（`9b9d4e316b28`）凑齐卡片记录的「两条钉死向量」。`script/gnGen.test.js` 的钉向量用例逐条读该 json，23 例全过；args.gn 快照不受影响（`dev` 不进构建键哈希，快照里的 `web0_dev = false` 是另一口径的固定值）。
- **README 口径**：「编译不过就在标准输出报错」改为「编译不过就报错、当前脚本原样保留（`--test` 下报错进标准输出，其余进客户端日志）」；「稳态重载数毫秒」改为「重载耗时空载 4–16 ms，机器高负载下二三十毫秒以上」。先改 `i18n/zh/README.md`，仓库根 `bun x mdt` 生成 `README.md`。
- **夹具与共享样板收口**：`reload_fixture.mjs` 的 `stale ≤ 1` 是时序断言（UI 线程繁忙时该窗口能超过一个 tick 周期），改为只记录不断言，两个结构性断言（带旧 nonce 的 tick 不回来、module cache 统计行之后不再有旧 tick）保留，`test/client/README.md` 同句改写；`dev_reload.cc` EOF 时把 carry 里无换行的残留按行协议处理（尾行 `reload` 无换行也生效，尾随 `\r` 照旧去掉）；`ResetPolicyForReload` 的规则表回基线与 `any_window` 复位合成一次加锁（原 `PublishPolicy` 释放锁后又加锁复位，中间一拍「规则已回基线、冻结仍真」），`RebuildPolicy` 路径语义不变；`client_proc.mjs` 的 `spawnClient` 补 `error` 处理（`WEB0_APP` 无效时 FAIL 行加退出码 1，不再裸栈）。
- **夹具结果**（全程机器高负载，功能断言全过，计时只记录）：`interrupt_entry_fixture.mjs` 两场景过（拒收保 run 不退、修好 reload 到 `ready:B`；放行场景旧 tick 不回来、新 run 就绪）；`reload_fixture.mjs 10` 过（本轮 p50 32 ms、max 89 ms，第 1 轮在途 stale tick 1 条，只记录）；`bad_entry_fixture.mjs` 过；`mem_nowin.mjs` 20 轮 +400 KB 后平坦。
- **生产验证**：`web0_dev=false` 重建后 `llvm-nm -C` 核对 `runtime.o`、`host_thread.o`、`module_loader.o`（`obj/web0/host_runtime/`）与 `config.o`、`browser_main_parts.o`（`obj/web0/web0_client/`）对全部 dev 符号（含新增的 `CanContinue` 收口无新符号）零定义零引用；`dev_reload.o` 只剩 `#else` 空桩 `StartDevReloadListener`（链接期 GC）。生产客户端 `--test` 冒烟：往 stdin 写 `reload` 并关闭 stdin，tick 照常、无任何 reload 输出、不退出。
- **测试**：`bun test --path-ignore-patterns='engine/**'` 150 例全过；`script/gnGen.test.js` 23 例全过（含补齐的 linux 钉向量），args.gn 快照无变化。`./test.sh` 的 cargo nextest 全量 `--no-fail-fast` 重跑：327 例 323 过，1 失败（`web0_app_sysinfo` 的 watch 计时用例）+ 3 超时（`web0_plugin_derive::fast_compile` 三个编译用例超 60s 被终止）——即两类已知负载假失败；单独重跑确认：`web0_app_sysinfo` 整包 18 例全过，`web0_plugin_derive` 用仓库自带 `ci` profile（300s 超时）18 例全过（3 例 slow）。
