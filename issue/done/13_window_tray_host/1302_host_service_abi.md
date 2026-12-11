# 1302 宿主服务 ABI：窗口原语与 UI 线程投递

目标包: embed, web0_plugin_sys, web0_plugin
目标文件: ./embed/include/web0_plugin.h, ./embed/plugin/host_service.h, ./embed/plugin/host_service.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_context.cc, ./embed/plugin/plugin_env.cc, ./embed/plugin/plugin_frame_observer.cc, ./embed/client/window_mgr.h, ./embed/client/window_mgr.cc, ./embed/client/window.h, ./embed/client/window.cc, ./embed/client/browser_main_parts.h, ./embed/client/browser_main_parts.cc, ./embed/client/renderer_client.cc, ./embed/platform/native_window.h, ./embed/platform/mac/window_mac.mm, ./embed/BUILD.gn, ./crate/sdk/plugin/src/host.rs, ./crate/sdk/plugin/src/lib.rs, ./crate/sdk/plugin/src/env.rs, ./crate/sdk/plugin/src/error.rs, ./crate/sdk/plugin/tests/value.rs, ./crate/sdk/plugin_sys/src/lib.rs, ./crate/sdk/plugin_sys/tests/layout.rs, ./crate/sdk/plugin_sys/tests/c/probe.c, ./embed/plugin/plugin_host_test.cc
前置依赖: 0301, 0302, 0306, 1301

## 一、闭环目标

把窗口管理器与「把闭包投到 Browser UI 线程执行」经版本化 C ABI 暴露给 Rust 插件：窗口创建、关闭、显隐、边界读写、程序化移动、原生拖拽、鼠标透传与转发、形态、平台能力查询、窗口事件订阅，以及 `ui_post`。全部异步往返，发起方可以是渲染线程、Worker 线程或主脚本线程。每个调用都带宿主填的调用者身份，JS 给不了。

## 二、核心设计与规范要求

1. ABI 升到 `0x00010006`，在 `spawn_blocking` 之后追加一组，只追加不改旧字段。追加状态码 `WEB0_PL_ERR_NOT_ALLOWED = 7`、`WEB0_PL_ERR_NO_WINDOW = 8`、`WEB0_PL_ERR_UNSUPPORTED = 9`、`WEB0_PL_ERR_STATE = 10`。`host_check` 只要求到 `spawn_blocking`；新组由 `window_check` 按 `struct_size` 判定，缺组时窗口函数返回 `ERR_ABI`，旧的同步/异步插件照常工作。
2. 调用者 `web0_pl_caller_t { abi_version, struct_size, kind, window_id, context, token_hi, token_lo, origin }`：`kind` 是 `HOST/PAGE/WORKER`，`context` 是宿主上下文 id（不是指针），`token_hi/lo` 是 frame 或 worker token，`origin` 只在调用期借用。`caller_get(env, out)` 同步返回身份，和 `window_cap` 一样是纯数据查询，不往返 UI。`window_id` 只是提示，UI 侧按 token/context 重新解析并核对。
3. 身份来源：
   - frame 的 `LocalFrameToken` 在 `PluginFrameObserver` 可得；UI 线程用 `RenderFrameHost::FromFrameToken` → 主 frame → `WebContents::FromRenderFrameHost` → `WindowManager::FindByContents` 解析窗口。宿主建一张 `WindowByFrame` 注册表，在主 frame 提交时登记、窗口销毁时注销；`PluginContext` 只存 token，调用时现查，导航后不会指向旧窗口。
   - worker 目前只有 origin，没有公开 token：按 origin 解析所属窗口；同源窗口多于一个时拒绝（`ERR_NO_WINDOW`），不猜。完整的 worker token 需要给 `DidInitializeWorkerContextOnWorkerThread` 扩一个 token 参数，记在卡片“未做”里，由 1603/后续补丁接。
   - 主脚本没有 `PluginContext`：`web0:window` 保持 1607 的 C++ 路径（`caller_is_host`、全能力）；若 1603 把插件绑进主脚本，再在主脚本线程建 `kind=HOST` 的上下文。
4. 异步完成：宿主没有“反向 future”，每个窗口调用返回一个宿主分配的完成槽 token，并带走本次 poll 的 `web0_pl_waker_t`。调用在 UI 线程完成后写结果并 `wake`；插件下次 poll 用 `call_take(env, token, result)` 取走并释放槽。`ok` 之后槽归宿主，`call_take`/`call_cancel`/上下文关闭三选一释放；`waker.ctx == 0` 的 fire-and-forget 由 UI 完成后自己释放。`call_take` 返回 `PENDING` 时保留槽；`Closed` 表示已取消。结果结构 `web0_pl_result_t` 带 status、平台错误码、window_id/generation、cap、订阅 id 与 state；`message` 只在 `call_take` 调用期可读。
5. `PluginContext` 增加进程唯一 id、调用者种类、origin 文本、frame/worker token 与 runner；`Close` 先 `HostServiceContextClosed(id)` 取消所有 call token 与订阅，再关异步表、句柄、缓冲。UI 完成时只碰原子量与 `wake`，不碰 V8；排队中的任务看到 context 已删就丢弃，绝不野指针。
6. 窗口原语补齐：`WindowManager`/`Window` 现只有 create/close/move/drag/ignore-mouse/bounds-get/state。本卡加上 `Show`/`Hide`、内容区边界写入、运行期形态（透明/置顶/穿透/转发/可缩放/全屏/装饰，平台不支持的返回 `UNSUPPORTED`）、标题、最小化/最大化/还原/聚焦，以及合并写入的完成回调（`MoveTo`/边界写在 UI 线程只应用最后一条，所有等待者都收到应用后的结果）。`NativeWindow` 按平台补 `Show/Hide` 与运行期形态设置；macOS 先做全，其余平台按能力拒绝。
7. 合并：同一窗口的 `move` 与 `bounds_set` 在 UI 侧各保留最新一条，应用一次并完成所有等待者；`drag`、`ignore_mouse` 不合并，按调用顺序各一次。窗口关闭期间排队的写以 `ERR_NO_WINDOW` 完成；关闭事件发给订阅者。
8. 事件：`window_on(env, caller, id, kind_mask, cb, call, out_subscription, out_token)` 把 `{data, call, drop}` 放进订阅表；UI 事件按 `(subscription, kind)` 合并，最多一个在途任务，投到上下文 runner，进 `HandleScope`/`Context::Scope` 后调 `cb->call(env, data, event)`，异常用 `TryCatch` 吞掉并记日志。`window_off` 同步标失效、投 UI 删除，回调数据在 JS 线程 drop 一次；上下文关闭取消全部订阅并 drop，窗口关闭先发 `closed` 再删除该窗口的订阅。`WindowEventKind` 补 `closed/shown/hidden`。0308 的 `JsChannel` 未实现，本卡自带这条轻量传输，不依赖它。
9. `ui_post(env, caller, task, call, out_token)`：`task { data, run, drop }` 投到 UI 线程执行，`run` 不碰 V8、不调宿主，返回 status 进结果；`run` 超过 16 毫秒记一条日志；`drop` 在 UI 线程（跑过）或 JS 线程（没跑）恰好一次。
10. SDK `host.rs`：`Caller`/`WindowCapabilities`/`HostError`（`thiserror`）与 `Call<T>`、`RunOnUi<F, R>`。`Call<T>` 是不带运行时的手写 future：第一次 poll 调 C 函数、寄存 waker，第二次 poll `call_take`，Drop 时 `call_cancel`；`!Send`，只在 JS 线程 poll。`HostError` 实现 `From<HostError> for JsError`，宏里的 `?` 能直接转。`Env::caller()`、`Env::capabilities()` 同步，`Env::create_window`/`window(id)`/`run_on_ui(f)` 走上面的槽与 waker。能力快照在建立上下文时缓存一份，只用于提前提示；UI 线程总会再判一次。
11. 线程与关停：所有 UI 任务用弱指针绑定 `BrowserMainParts`，窗口管理器在 `window_mgr_.reset()` 之后到达的任务直接丢弃；`WindowManager` 的入口加 `DCHECK_CURRENTLY_ON(BrowserThread::UI)`。`PluginContext` 的 runner 为空时，挂起的窗口调用以 `ERR_ARG` 立即拒绝，不等待一个不会到来的 wake。

## 三、测试

- `plugin_sys`：新结构/常量/函数表布局与 `probe.c` 对齐；`host_check` 仍只到 `spawn_blocking`，`window_check` 对短表返回 `ERR_ABI`。
- 假宿主（`tests/value.rs`）：`caller_get`、`window_cap`、窗口调用、`call_take/call_cancel`、`ui_post` 的 fake；`Call<T>` 的 Pending→wake→take、错误映射（NotAllowed/NoWindow/Unsupported/State/Closed）、Drop 取消；`run_on_ui` 结果；`env.caller()`。
- 宿主测试（`plugin_host_test.cc`，无 V8/content）：用假 `HostUi` 与 `base::TestSimpleTaskRunner` 验：
  - 一次调用只投一个 UI 任务，完成后 `call_take` 释放一次；零 waker 的调用完成后自释放；
  - 上下文关闭取消全部 token，`call_take` 得 `ERR_CLOSED`，迟到的完成被丢弃；
  - 同一窗口两次 `move` 只应用一次、两个等待者都完成；
  - `window_cap` 不投任务；`window_on` 在 `Allow` 拒绝时不投递、回调数据 drop 一次；`off` 与窗口关闭后不再有事件；
  - 短 caller/call/result 结构返回 `ERR_ARG`/`ERR_ABI`。
- 真实客户端（窗口实际显隐/边界/形态、frame token → 窗口、真实 `BrowserThread` 与渲染线程断言、1000 次并发与导航销毁、16ms 预算）归 1306/0309 的真机用例；本卡先把 UI 侧与 ABI 用假 `HostUi` 测透。
- `./test.sh`、`./sh/clippy.sh`、`bun script/build.js web0:web0 web0:web0_plugin_host_test` 全绿。

## 四、相对参考路径

- `./engine/src/content/public/browser/browser_thread.h:68`
- `./engine/src/base/task/bind_post_task.h:20`
- `./engine/src/content/public/browser/render_frame_host.h:178`
- `./engine/src/content/public/browser/web_contents.h:459`
- `./engine/src/content/public/browser/dedicated_worker_service.h:29`
- `./engine/src/content/public/renderer/content_renderer_client.h:433`
- `./engine/src/third_party/blink/public/web/web_local_frame.h:243`

## 五、验收标准与执行命令

- ABI `0x00010006` 追加完成，`host_check`/`window_check`、`plugin_sys`、`layout.rs`、`probe.c` 同步。
- `cargo test -p web0_plugin -p web0_plugin_sys -p web0_plugin_derive`、`./test.sh`、`./sh/clippy.sh` 通过。
- `bun script/build.js web0:web0 web0:web0_plugin_host_test` 通过，宿主测试全绿。
- 未做：worker token 的公开 API（需 content/Blink 补丁）、真实客户端的多线程与窗口行为用例（归 1306/0309）。

### 实现记录

已按上面的设计落地，与最初设想的差异与取舍记在这里。

ABI：

- `embed/include/web0_plugin.h` 升到 `0x00010006`，在 `spawn_blocking` 之后追加 17 个入口：`caller_get`、`window_cap`、`window_create`、`window_close`、`window_show`、`window_hide`、`window_bounds_get`、`window_bounds_set`、`window_move`、`window_drag`、`window_ignore_mouse`、`window_shape_set`、`window_on`、`window_off`、`ui_post`、`call_take`、`call_cancel`。
- 追加状态码 `ERR_NOT_ALLOWED`、`ERR_NO_WINDOW`、`ERR_UNSUPPORTED`、`ERR_STATE`；`caller`、`call`、`rect`、`window_state`、`result`、`window_options`、`event`、`ui_task` 与 `WEB0_PL_SHAPE_*`、`WEB0_PL_WINCAP_*`、事件种类都按计划加入。
- `host_check` 仍只要求到 `spawn_blocking`；`window_check` 是新的一组检查，在 `crate/sdk/plugin_sys` 里，短表返回 `ERR_ABI`、缺入口返回 `ERR_ARG`。`layout.rs`、`probe.c` 与 `tests/c/plugin.c` 同步。
- `caller`、`call`、`result` 的形状由 `CallerStructOkay`/`CallStructOkay`/`ResultStructOkay` 判定；`caller_get` 的 `origin` 与 `call_take` 的 `message` 在插件线程上借用，靠 thread-local 字符串活过入口返回。

宿主服务：

- 新文件 `embed/plugin/host_service.h/.cc`，不含 content/Blink：上下文注册表、调用槽、订阅表都在一个锁下，UI 侧的 `HostUi` 接口负责窗口操作与能力判断。`RunWindowOp` 改为带回调用：合并写入的 `move`/`bounds_set` 在下一次循环轮次完成，所有等待者都收到应用后的矩形。
- 完成与取消：槽有 pending/done/cancelled 三个状态；UI 完成后在锁外 `wake`；零 waker 的调用完成时由宿主释放；`call_cancel` 与 `call_take` 三选一释放。`ui_post` 的块用一次 CAS 决定由 UI 线程（跑过）还是发起线程（没跑）释放。
- 上下文关闭：`PluginContext::Close` 先 `UnregisterContext`（取消全部 token、在上下文线程上 drop 订阅数据），再关异步表、`context_destroyed`、句柄与字节。`SetUi(nullptr)` 取消剩余调用，并让迟到的 UI 任务不触碰任何东西。
- 事件：UI 侧把 `WindowManager` 的 `WindowEvent`/`WindowClosed` 转给服务；每 `(订阅, 种类)` 最多一个在途任务，最新事件由在途任务取走。窗口关闭先投 `closed`，再同一临界区标 `closing` 并投清理任务，两者在同一 runner 上有序，之后不再有该窗口的事件。`window_off` 在上下文线程上失效，并把 drop 投到该线程的 runner，排在进行中的回调之后、恰好一次；回调里停自己的订阅不会在自己的帧里释放数据。
- `window_on` 的 token 约定：订阅 id 当场返回，`out_token` 恒为 0（这一组没有需要等待的调用）；UI 线程异步校验身份，拒绝时在上下文线程上 drop 数据，不再产生事件。

身份与窗口原语：

- `PluginContext` 带 `kind`、frame/worker token 与 `host_id`。frame token 来自 `WebLocalFrame::GetLocalFrameToken()`，在 `Window::DidFinishNavigation` 里于错误页分支之前登记到 `WindowManager`；导航后旧 token 注销，调用现查，不指向旧窗口。
- worker 只有来源站点：`WindowManager::FindByOrigin` 恰好一个才认，多于一个返回 `NO_WINDOW`。完整 worker token 仍需 content/Blink 补丁，记在“未做”。
- `WindowManager`/`Window` 新增 Show/Hide、内容区写入（合并完成）、运行期形态、标题与最小化/最大化/还原/聚焦；入口加 `DCHECK_CURRENTLY_ON(BrowserThread::UI)`。`NativeWindow` 补 `Show`/`Hide`/`SetTransparent`/`SetDecorated`/`SetAcceptEvents`/`SetForwardMouse`/`Focus`/`IsFocused`，macOS 全做，能力位 `show_hide`/`live_shape`。
- `move` 与 `bounds_set` 在 `WindowManager` 里各保留最新一条，`Flush*` 应用一次并完成全部等待者；窗口关闭时排队的写在 `Drop` 里以失败完成，UI 侧映射为 `NO_WINDOW`。

UI 侧：

- 新文件 `embed/client/host_service_ui.h/.cc`：`HostServiceUi` 在 `PreMainMessageLoopRun` 建立并 `Start()`（发布能力快照、`SetUi(this)`），在 `PostMainMessageLoopRun` `Stop()`（`SetUi(nullptr)`、置空管理器）后销毁。所有投递持自身引用，停下之后的任务直接返回。
- 创建窗口的 1602 校验从 `OpenWindowOnUi` 抽到 `embed/client/window_create.h/.cc` 的 `CreateWindowChecked`，主脚本 `open` 与 `window_create` 共用。
- 插件侧的创建与每个操作都在 UI 线程解析身份、过 `WindowManager::Allow`，再落原生调用。

SDK：

- 新模块 `crate/sdk/plugin/src/host.rs`：`Caller`、`WindowCapabilities`、`WindowOptions`、`WindowState`、`WindowEvent`、`HostError`（`thiserror`）、`Call<T>`、`RunOnUi<F, R>`、`Window`，以及 `Env::caller/capabilities/create_window/window/run_on_ui` 与同名的模块级函数（异步函数拿不到 `Env` 跨 `.await`）。
- `Call<T>` 第一次 poll 调 C、寄存 waker，第二次 `call_take`，Drop 调 `call_cancel`；`!Send`。waker 是进程内 id 加一张 `BTreeMap` 表，id 不重用。`RunOnUi` 用共享的结果槽与同一套 token。
- `HostError` 实现 `From<HostError> for JsError`，导出函数里的 `?` 直接转异常。

测试：

- `cargo test -p web0_plugin -p web0_plugin_sys -p web0_plugin_derive` 通过；`./test.sh` 183 个测试全过；`./sh/clippy.sh` 无警告。
- `bun script/build.js web0:web0 web0:web0_plugin_host_test` 通过；`web0_plugin_host_test` 的 12 个 `HostService` 用例覆盖一次调用一个 UI 任务、take/cancel、零 waker、上下文关闭、能力快照不投任务、订阅事件合并与 drop 一次、拒绝的订阅、窗口关闭先 closed 后清、`ui_post` 的正常/取消/拒绝、短结构。
- `tests/value.rs` 的假宿主补了窗口组：`caller_get`、`window_cap`、各窗口操作、`call_take`/`call_cancel`、`window_on`/`off`、`ui_post`；新增 9 个用例覆盖身份、能力、Pending→wake→take、错误映射、Drop 取消、两次调用排队、UI 任务往返与取消、订阅收发与 drop。

未做（保持现状，由后续卡片接）：

- worker 的公开 token：需要给 `DidInitializeWorkerContextOnWorkerThread` 扩参数，当前按来源站点解析。
- 真实客户端的窗口行为与多线程用例（真实显隐/边界/形态、frame token → 窗口、真实 `BrowserThread`、1000 次并发与导航销毁、16ms 预算）归 1306/0309。
- `WindowManager` 的 move/bounds 合并只在真实客户端成立，本卡的宿主测试没有 content，合并逻辑由代码审查与 1306 覆盖。
- 窗口标题、最小化/最大化/还原/聚焦已有原语，但本版 ABI 没有开放对应入口。

### 审阅修复

第一轮只读审阅的 P0/P1 与列出的 P2/P3 已修，记录如下。

ABI 与 SDK 的表读取：

- 窗口组每个入口在读取前先看宿主表的 `struct_size`：短表返回 `HostError::Abi`，不读表末尾。`window_check` 的长度要求改为整组末项 `call_cancel`。新增用例：把 `0x00010005` 的表（截到 `spawn_blocking`）换进全局表，调 `env.caller()` 得到 `Abi` 的 `THROW`，用 RAII 换回。
- `HostError` 带宿主的消息与数值码（`of_result` 读 `web0_pl_result_t`），`From<HostError> for JsError` 把它们带进异常；`PENDING` 单独映射，未知 `CallerKind` 落到 `Unknown`。
- waker 表改成带 generation 的 slab（槽位复用，id 不重用），`wake_of` 在 `entry::guarded` 里跑；`Call`/`RunOnUi` 实现 `Unpin`，用 `get_mut`，去掉多余的 `Rc` 标记；`create_window` 按值收 `WindowOptions`，不再克隆 URL；`Call`/`RunOnUi` 类型标 `#[must_use]`。
- `window_check` 的说明与 README（英文与 zh）补上旧宿主的行为：窗口调用立即 `ERR_ABI`，旧组照常。

服务与 UI：

- 调用/订阅的登记与 `PostToUi` 在同一把锁里完成（`PostToUiLocked`/`AddCallLocked`），`SetUi(nullptr)` 无法插在两者之间；投递失败在同一临界区删表项，块归插件。新增“投递中关停”用例：块只释放一次，槽以 `ERR_STATE` 完成。
- `SetUi(nullptr)` 把在途调用标成 `ERR_STATE` 并在锁外唤醒；`PostToUi` 在 hub 已关时返回 false；`WindowClosed` 在同一临界区标 `closing`，关闭后不再有事件；`window_off` 的 drop 投到 runner。
- 创建失败区分 `NOT_ALLOWED`（策略）与 `UNSUPPORTED`（平台），URL/选项不合法是 `ARG`；`Window::SetFullscreen` 与运行期透明的 `SynchronizeVisualProperties` 都判空；运行期透明同时更新页面底色。
- 形态按位校验：`ShapeBitsStatus` 把未知位判 `ARG`、平台做不了的位判 `UNSUPPORTED`、运行期还要求 `live_shape`；创建期的 `ShapeSupported` 覆盖 `fullscreen`/`forward_mouse`/`accept_events`。纯函数在宿主测试里覆盖。
- 同源子 frame 的上下文改用顶层 frame 的 token，窗口调用不再落到 `NO_WINDOW`；真实客户端的 frame→窗口用例仍归 1306。
- `move`/`bounds_set` 的合并状态抽成 `embed/client/window_write.h` 的 `WindowWrite<T>`，在宿主测试里验证“最新值生效、每个等待者恰好一次”；关闭中的写以失败完成，`Window::Close` 置 `closing`。真实 `WindowManager` 的用例仍归 1306/0309。
- `StartDrag`/`SetIgnoreMouse`/`Allow`/`StateOf`/`OnWindowEvent`/`Drop`/`OnWindowClosed` 补 `DCHECK_CURRENTLY_ON(BrowserThread::UI)`；删掉未用的 `ContextAlive`；`KindBit` 用 `kEventKindCount`。
- 标题与最小化/最大化/还原/聚焦仍是 `Window` 上的原语，本版 ABI 未开放入口，已在 `window.h` 注明。

测试补充：

- `HostService`：投递中关停（drop 一次、`ERR_STATE`）、外部上下文 take、越界掩码、关窗后无事件、短 `ui_task`、回调内 off 的 drop 顺序、形态位、合并写。
- SDK：旧宿主短表、宿主消息与码进入 `JsError`。
