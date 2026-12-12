# 1610 主脚本运行时、生命周期与消息通道审查修订

目标包: embed
目标文件: ./embed/client/host/runtime.cc, ./embed/client/host/runtime.h, ./embed/client/lifecycle.cc, ./embed/client/lifecycle.h, ./embed/client/browser_main_parts.cc, ./embed/client/browser_main_parts.h, ./embed/client/host/module_loader.cc, ./embed/plugin/host_service.h, ./embed/plugin/host_service.cc, ./embed/plugin/plugin_context.cc, ./embed/plugin/v8_util.h, ./embed/plugin/plugin_host_test.cc, ./embed/plugin/lifecycle_test.cc, ./issue/done/16_main_script_capability/1605_perf_rule.md
前置依赖: 1303, 1604, 1605, 0209

## 一、闭环目标

第二轮审查落在主脚本运行时、应用生命周期、宿主服务与消息通道的条目在本卡收口。主控已分流：快速调用、V8 测试台与 derive 的条目在 0311，窗口、托盘与 `web0:window` 的页面侧在 1307；本卡只做其余部分，并写清同一函数里的边界——`0209` 已把 `TextOf`/`StringOf` 迁到公共头、把 `Opened` 与 `PluginsLoaded` 合流、把三份 `StateError` 合一（其第 3、4 条），本卡不重复；`1307` 收口窗口 `set`/`boundsSet` 的参数解析、`WindowOp` 的逐边掩码与 `title_have`（其第 28-40 条），本卡不碰这两个分支，只改同文件里的 `send`、`onHostMsg`、`off`、`on`、`keepAlive`、`exit` 与 `new_window` 的答复。

先修三个必然故障：`new_window` 的接管答复从不落到 ask 上，接受路径也永远不建窗；最后一个保活来源释放时不复查零窗口；入口失败且已有窗口时既不退出也不关窗。再把宿主服务的锁外裸指针、投递失败、事件在途上限的真实语义与测试强度收口；最后清死代码、重复与两套订阅 id 的重叠。

## 二、核心设计与规范要求

除注明外，位置按符号给出，落地时按符号找，行号只作定位。

### 运行时与生命周期

1. `new_window` 的接受路径永远不建窗：`embed/client/host/runtime.cc` 的 `Runtime::AppNewWindowAnswer`（约 2248 行）只调 `services_.new_window_answer.Run(request, open, ask)`，从不调 `AppEvents::AnswerAsk`；全仓只有 `AppPreventQuit`（约 2287 行）调过它且传 false，ask 恒为 `PendingAsk::State::kPending`。`embed/client/browser_main_parts.cc` 的 `NewWindowAnswerOnUi`（约 596-611 行）要求 `AskState(request) == kOpen` 才继续，于是接受答复只走 `web0: no window for ...` 日志。改法：在 `ReadOpenOptions` 成功、`services_.new_window_answer.Run` 之前调 `AppEvents::Get().AnswerAsk(request, open)`（`AnswerAsk` 自带锁，任何线程可调）；拒绝（`open == false`）也要答成 `kBlocked`。`NewWindowAnswerOnUi` 保留 `AskState` 判断，用来裁决与 2 秒 deadline 的竞态。测试：`--test main.js` 里页面 `window.open('page.html')`，主脚本 `answer({ url: 'app://localhost/other.html' })` 后新窗口确实出现且加载 other.html；`answer(null)` 不建窗；2 秒后再答不建窗。

2. 释放最后一个保活来源不复查零窗口：`browser_main_parts.cc` 的 `KeepAliveOnUi`（约 650-657 行）只做 `ProcessKeepAlive().Add/Release`，零窗口的判断只在 `AfterAllWindowsClosed`（约 178-192 行）；`HostDoneOnUi`（约 362-369 行）又抄了一遍同样的判断。于是零窗口时 `keepAlive(false)` 或托盘来源移除不会退出。改法：抽 `void MaybeExitOnIdle()`（声明在 `browser_main_parts.h`）：`quitting_` 为真直接返回；`window_mgr_` 非空返回；`ProcessKeepAlive().Any()` 为真返回；否则 `BeginExit(std::nullopt, /*ask=*/true)`。`AfterAllWindowsClosed`（quitting_ 时仍 `Quit()`）、`KeepAliveOnUi`、`HostDoneOnUi` 成功路径三处共用；托盘来源（1307 第 26 条的 ABI）落地时直接调用它。测试：端到端 `--test main.js`：`keepAlive(true)` 后关最后一个窗口进程不退，`keepAlive(false)` 后退；有窗口时 `keepAlive(false)` 不退。

3. 入口失败且已有窗口时既不退出也不关窗：`browser_main_parts.cc` 的 `HostDoneOnUi`（约 348-358 行）在 `!ok` 时只有 `window_mgr_->empty()` 才 `Quit()`，已有窗口就留着。1604 卡三、测试要求「入口顶层抛错：退出码 1，没有残留窗口」，1601 第 7 条要求退出码 1。改法：失败分支直接 `BeginExit(1, /*ask=*/false)`（关全部窗口、不走 `before_quit`，宿主线程已经结束，问了也没有人答）；成功路径改调 `MaybeExitOnIdle()`。测试：`--test` 一个先 `open()` 再 `throw` 的入口：退出码 1，stderr 有 file:line，没有窗口残留。

4. 主脚本 `on(kinds, cb)` 省略 `win` 得到永不触发的订阅：`runtime.cc` 的 `HostWindowOpCallback` 的 `"on"` 分支（约 513-548 行）用 `BuiltinWindowIdArg(context, info, 2)`，缺省为 0；`HostService::Subscribe` 接受 0；`embed/client/host_service_ui.cc` 的 `CheckWindow` 对 host 无条件放行（`Allow` 的 `caller.is_host` 直接返回 true），订阅被激活，而 `HostService::WindowEvent` 只在 `subscription.window_id == window_id` 时投递，窗口 id 从 1 起，永不相等。改法：在 `HasPendingException` 检查之后、分配 `HostWindowEvent` 之前，`window_id == 0` 抛 TypeError（"on takes the window it watches"）；主脚本没有「自己的窗口」，必须带 `win`。测试：`--test` 主脚本 `on(['closed'], cb)` 抛 TypeError 且不产生订阅；`on(['closed'], cb, win)` 正常收到。

5. 参数 getter 的脚本异常被 `send`/`onHostMsg` 盖掉：`runtime.cc` 的 `"send"` 分支（约 569-613 行）在 `BuiltinWindowIdOf` 返回 0 后直接 `ThrowException(NoWindow)`；`"onHostMsg"` 分支（约 614-632 行）在 `ChannelNamesOf` 返回 false 后直接抛 TypeError。`BuiltinWindowIdOf` 对 Proxy 调 `GetPrivate`、`ChannelNamesOf` 对数组元素调 `Get` 时可能已经挂起异常，`ThrowException` 会把脚本自己的异常换成 TypeError。改法：两个分支解析后先 `if (isolate->HasPendingException()) return;`，再判 0 / 抛自己的 TypeError，和 `"on"` 分支（约 527 行）一致。测试：`--test` 主脚本把 Proxy 或带抛异常 getter 的数组传给 `send`/`onHostMsg`：脚本收到原异常，没有第二个 TypeError，也没有发送/订阅。

6. `off(id)` 的 double 到 uint64 是 UB：`runtime.cc` 的 `"off"` 分支（约 549-568 行）用 `BuiltinNumberArg` 收 double 后 `static_cast<uint64_t>(subscription)`；`embed/plugin/plugin_context.cc` 的页面 `off`（约 1898-1915 行）同款。`-1`、`NaN`、`1e30` 是未定义行为，字符串 `'1'` 也会被 `NumberValue` 接受。改法：抽 `bool SafeSubscriptionId(v8::Isolate*, v8::Local<v8::Value>, uint64_t*)`，放 0311 建立的 `embed/plugin/v8_util.h`（0209 的前置已含 0311，落到本卡时该头已在）：只接受 `IsNumber`、`std::isfinite`、整数值且落在 `[0, 2^53-1]`（JS 安全整数）；失败抛 TypeError。`Runtime::AppOff`（约 2230-2245 行）的 `Int32Value` 也走同一 helper 校验，负数不再静默变成 2^64-1。测试：`off(-1)`、`off(NaN)`、`off(1e30)`、`off('1')` 都是 TypeError 且无副作用；`off(1)` 与 `app.off(1)` 正常。

7. 宿主到页面的消息没有在途上限：`embed/plugin/host_service.cc` 的 `SendToPage`（约 993-1022 行）每条消息都 `PostToUiLocked` 投一个 UI 任务，只查单条 1 MiB；`kHostMessageInFlightMax`（1024）只用在页面到宿主的 `PostHostMessage`（约 881 行）。主脚本循环 `send` 可无限堆积 UI 任务（每条最多 1 MiB），UI 线程忙时 OOM。改法：`HostService` 加 `size_t send_in_flight_ = 0`（`lock_` 下）：`SendToPage` 在锁内先判 `>= kHostMessageInFlightMax` 就日志并返回 false，否则 `++send_in_flight_` 再投递；投递失败回滚；`RunSendOnUi` 在锁内 `if (send_in_flight_ > 0) --send_in_flight_;`（`SetUi(nullptr)` 后残留的任务即使跑也不下溢）。`runtime.cc` 的 `send` 分支在 `SendToPage` 返回 false 时抛具名 `StateError`（"the message to the page was not taken"），不再静默。测试：`plugin_host_test.cc` 的 `SendToPage` 连发 `kHostMessageInFlightMax + 1` 条、runner 不跑：最后一条 false，`FakeHostUi` 的待跑任务数停在 `kHostMessageInFlightMax`；跑完 UI 任务后再发一条成功。端到端：主脚本 `for` 循环 `send` 到满载时脚本收到 `StateError`。

8. 退出流程中的 `exit(code)` 丢码：`browser_main_parts.cc` 的 `BeginExit`（约 465-473 行）先 `if (quitting_) return;` 再 `if (code) exit_code_ = *code;`。退出流程已经开始（`before_quit` 等待中、窗口正在关）时，脚本再调 `exit(3)`，3 被丢掉，进程按原码退出。改法：把落码移到 `quitting_` 判断之前；`quitting_` 时其余流程不变（不重开一个流程）。测试：`--test` 主脚本在 `before_quit` 回调里不答、紧接着 `exit(3)`（或连续两次 `exit`）：退出码是 3。

9. ⌘Q 不发 `window_all_closed`：`browser_main_parts.cc` 的 `RequestQuit`（约 80-87 行）直接 `BeginExit`，`AllWindowsClosed`（约 161-176 行）才发事件；1604 卡二、第 65 行写的是「⌘Q（`RequestQuit`）与归零（`AllWindowsClosed`）都先发 `window_all_closed` 再问 `before_quit`」。改法：抽 `void DeliverAllWindowsClosed(base::OnceClosure done)`：有订阅时投递并 `BindPostTaskToCurrentDefault` 回来，没有订阅直接跑 `done`；`AllWindowsClosed` 与非 quitting 的 `RequestQuit` 共用，回调里再进 `AfterAllWindowsClosed`/`BeginExit`。事件与 `before_quit` 走同一条宿主 runner，顺序自然保持。测试：`--test` 主脚本订阅两个事件并按 ⌘Q（或手工等价入口）：有窗口时日志顺序 `window_all_closed` 在 `before_quit` 之前；零窗口时 ⌘Q 仍发一次 `window_all_closed`（这是新的退出请求，不是重复的零窗口通知）。

10. `app.on([], cb)` 抛「脚本已经没了」：`runtime.cc` 的 `AppOn`（约 2164-2227 行）对空数组得到 `mask == 0`，`AppEvents::Subscribe` 因 `kind_mask == 0` 返回 0，随后抛 "the startup script is gone"；词表合法、订阅并没有消失。改法：`names_ok` 之后、分配 `HostAppEvent` 之前 `if (mask == 0) throw TypeError("on takes at least one app event")`。测试：`--test` 主脚本 `app.on([], cb)` 抛 TypeError，且 `HasSubscriber` 不成立。

### 宿主服务

11. `RequestClose` 持 `lock_` 跑 `done`：`host_service.cc` 的 `RequestClose`（约 1289-1347 行）在 `{ base::AutoLock lock(lock_); ... }` 内，`ask.pending == 0` 时直接 `std::move(ask.done).Run(true)`；`done` 是调用方的东西，重入服务即死锁。改法：把 `done` 移出作用域，解锁后再 `Run(true)`；`pending != 0` 的路径不变。测试：`plugin_host_test.cc` 传一个会回调 `HostService::Get()`（如 `CallCount()`）的 `done`，断言返回而不是死锁。

12. UI 侧的裸指针与 `SetUi(nullptr)` 的 drop 线程：`host_service.cc` 有三处。(a) `DeliverCloseEvent`（约 1390-1393 行）在上下文线程 `CurrentUi()` 后直接 `ui->PostToUi(...)`，`SetUi(nullptr)` 与 `HostServiceUi` 的析构之间没有同步，指针可能是悬空的。(b) `SetUi(nullptr)`（约 346-355 行）在 UI 线程直接对未运行的 `UiCall` 调 `drop`，而 `embed/include/web0_plugin.h` 的 `ui_run_t` 注释承诺「没跑过就在上下文线程 drop」。(c) `CheckSubscription`（约 762-769 行）在投递时捕获裸 `ui_`，`SetUi(nullptr)` 之后任务照跑。改法：跨线程只用锁内的 `PostToUiLocked(ui_, task)`（读 `ui_` 与投递同一临界区，`SetUi(nullptr)` 同锁，返回后不再有新投递）；`DeliverCloseEvent` 改走它；`SetUi(nullptr)` 对 queued `UiCall` 把 `drop` 投到其 context 的 runner（`UnregisterContext` 已就地 drop 了已关 context 的块，剩下的必有 runner），无 runner（上下文也关了）才就地 drop；`CheckSubscription` 不再收 `ui` 参数，运行时在 UI 线程 `CurrentUi()` 重读，为空即判拒。`CurrentUi()` 只留给 UI 线程内部（`RunOpOnUi`、`RouteHostMessage`、`RunSendOnUi`）。同一文件的三段 `ui_call` 取消块（`SetUi` 约 346-355 行、`UnregisterContext` 约 422-431 行、`CancelCall` 约 585-592 行）与三处「有 runner 就投递、否则就地 drop」（`SetUi` 约 334-340 行、`SubscriptionChecked` 约 801-806 行、`Unsubscribe` 约 829-833 行）抽成 `CancelUiCall(const std::shared_ptr<UiCall>&)` 与 `DropOnRunner(runner, cb)` 两个助手。测试：`plugin_host_test.cc` 断言 `SetUi(nullptr)` 后未跑 `ui_post` 的 drop 在 context runner 的待跑队列里、跑一次恰好一次；`CheckSubscription` 在 `SetUi(nullptr)` 后拒合并 drop 一次；`DeliverCloseEvent` 在 `SetUi(nullptr)` 后不投递；助手化后现有 drop 计数用例全绿。

13. 投递失败被忽略：`host_service.cc` 的 `WindowEvent`（约 1106-1117 行）与 `RouteHostMessage`（约 955-956 行）不看 `SequencedTaskRunner::PostTask` 的 bool。失败时 `posted[channel]`、`in_flight` 或 `msg_li_` 条目永久留着，槽再也不投递、消息再也不释放。`RequestClose`（约 1344-1346 行）的 `PostDelayedToUi` 返回值也忽略，UI 拒投时关闭 ask 只能等 `SetUi(nullptr)`。改法：`WindowEvent` 的投递循环在失败时重新取 `lock_` 回滚该槽（`posted=false`、`latest_have=false`、`cap_dropped=false`，按第 14 条的计数规则回退 `in_flight`/`dropped`），顺序类递减 `in_flight`，并记一条 WARNING；`RouteHostMessage` 失败时在锁内 `msg_li_.erase(message)`；`RequestClose` 的 `PostDelayedToUi` 为 false 时立即 `DecideClose(request)`（prevented 标志已读，等价于 deadline 先到）。测试：`FakeHostUi` 的 `refuse_post` 下投事件/消息/关闭 ask：不泄漏、关闭 ask 当场裁决、日志有记录。

14. 事件在途上限的名与实不符：`embed/plugin/host_service.h` 的 `kEventInFlightMax` 注释写「The most event tasks one runtime may have in flight at once」，`Context::in_flight`（约 507-509 行）注释写「did not run yet」，但 `WindowEvent`（约 1094-1102 行）对被 cap 标丢的槽不递减，tombstone 任务仍占计数；新事件照样投递并 `++in_flight`。`plugin_host_test.cc` 的 `TheCapDropsTheOldestMergeableEvent` 自己造出 4100 个待跑任务（820 订阅 × 5 通道），`ASequentialEventNeverMergesOrDrops` 造 4200 个，都超过 4096。4096 全为顺序事件时 `DropOldestEventLocked` 找不到可丢槽，新 mergeable 任务仍投出且不记日志。改法：把「在途任务」拆成两个数——`Context::in_flight` 仍是已投未跑的任务数（每跑一个任务递减，含 tombstone，语义单纯），另加 `Context::dropped` 是其中「已被 cap 标丢、不会投递」的槽数：`DropOldestEventLocked` 标丢时 `++dropped`；被标丢的槽收到新事件（`posted[channel]` 为真、`cap_dropped` 转 false）时 `--dropped` 并刷新 `posted_seq`（第 15 条）；tombstone 的 `DeliverEvent` 在 `--in_flight` 的同时若自己的 `cap_dropped` 仍为真再 `--dropped`（订阅已不在时 dropped 少减，只会让上限更紧，不泄漏）。上限判据改成「有效投递槽」`in_flight - dropped >= kEventDeliverMax`，常量改名 `kEventDeliverMax`，注释改成「the most mergeable event deliveries one runtime may have queued at once; a slot the cap dropped still holds a task that runs and delivers nothing」，并同步 1605 卡二、第 2 条与三、测试的措辞（本卡执行）。同一处把 `kEventKindCount` 的两份合成一份：`host_service.h` 里没人用的私有常量删掉，`host_service.cc` 用 `constexpr int kEventKindCount = std::bit_width(static_cast<uint32_t>(WEB0_PL_EVENT_ALL));`，`KindBit` 用 `1u << kind` 并与 `WEB0_PL_EVENT_ALL` 相与；头里 `WindowEvent` 的注释「at most one task of a kind in flight」改成「at most one task of a channel in flight」。`DropOldestEventLocked` 返回是否丢到槽；没丢到（只有顺序事件）时记一条限频 WARNING，说明新事件照投、上限只约束有效投递槽。测试：改后 `g_delivered == kEventDeliverMax`、待跑任务仍为 4100（tombstone 不投递）、顺序 4200 全投；全顺序时新 mergeable 也投且有一条日志。

15. `posted_seq` 在槽复活后不更新：`host_service.cc` 的 `WindowEvent`（约 1086-1092 行）在 `posted[channel]` 为真时更新 `latest` 并清 `cap_dropped`，但 `posted_seq[channel]` 仍是第一次投递时的旧序号。`DropOldestEventLocked`（约 1120-1152 行）按旧序号挑「最旧」，会把一个刚刚装了最新状态的槽标丢，丢掉的是最新状态。改法：每次写入 `latest[channel]` 都把 `posted_seq[channel] = NextEventSeq()`（含 `posted` 为真的替换路径）；`DropOldestEventLocked` 的语义改为「最后一次更新最旧的槽」。测试：第 18 条。

16. `DropOldestEventLocked` 的扫描与日志：每次到上限都 O(订阅数 × 5) 全表扫，日志不带上下文。改法：扫描保留（只在 cap 命中时发生，维护有序容器是过度设计），日志补 `context` 与订阅数；第 14 条的计数改动后扫描只看 `posted && !cap_dropped`。测试：无行为变化，断言日志可读（不自动测）。

17. 关闭决策的测试分不清回调与 deadline：`plugin_host_test.cc` 的 `FakeHostUi::PostDelayedToUi`（约 721-728 行）用 `TestSimpleTaskRunner::RunPendingTasks`，延迟任务与普通任务一起跑；`DecideClose` 幂等，于是「回调跑完裁决」与「2 秒 deadline 裁决」在测试里无法区分。改法：`FakeHostUi` 把延迟任务收进自己的 `delayed_li`，新增 `RunDelayedTasks()`；回调路径的用例在 `RunPendingTasks()` 后断言已裁决、`delayed_li` 仍非空；deadline 用例只跑 `RunDelayedTasks()`。测试：两条用例各钉一种裁决，`PreventClose` 在 deadline 前落下仍能保住窗口。

18. 事件上限与合并的测试强度：`TheCapDropsTheOldestMergeableEvent` 只断言任务数与投递数，没验证丢的是最旧事件、也没覆盖槽复活。改法：测试的 deliverer 记录 `(subscription, kind)` 序列，断言被丢的四个是最早四个 moved 槽；再对被丢的槽发一条新 moved，断言它投递的是新状态而不是旧状态；`ThePresets...` 的强度问题归 0311 第 39 条，不在此。测试：同上。

### 清理与规范

19. 消息上限的文案与 channel 不对称：`runtime.cc` 的 `send`（约 602-605 行）和 `plugin_context.cc` 的 `postHost`（约 1962-1966 行）把 1048576 写在文案里；数据超限抛 RangeError，channel 超限却由 `SendToPage`/`PostHostMessage` 日志后返回 false，`send` 还静默。改法：文案用 `std::to_string(kHostMessageByteMax)`（或 `base::NumberToString`）生成；`send`/`postHost` 在 JS 侧先判 `channel.length() > kHostMessageByteMax`，超限抛 RangeError；服务侧的同名检查保留作最后防线。「先完整序列化再判 1 MiB」不改：clone 的大小只能序列化后知道，值本来就在同进程内存里，序列化器没有可设的上限。测试：恰好 1 MiB 通过，1 MiB+1 抛 RangeError；超长 channel 抛 RangeError 且无投递。

20. `PluginContext::MsgCallback` 不检查 `*body`：`plugin_context.cc`（约 1613-1618 行）`Utf8Value channel/body` 只判 `*channel`，随后 `std::string(*body, body.length())`；`Utf8Value` 失败时 `*body` 是 nullptr，以 nullptr 构造 string 是 UB。改法：`if (!*channel || !*body) return;`（后者记一条 WARNING）。channel 长度由第 19 条的发送侧 cap 保证，接收侧不加。测试：页面用孤立代理构造一个无法转 UTF-8 的字符串调 `__web0Msg`：进程不崩、无回调。

21. 重复逻辑与字符串（0209 之外的份）：`runtime.cc` 的七个 `MakeApp*`（`MakeAppName` 到 `MakeAppOff`，约 1833-1887 行）以及同形的 `MakeWindowOpen`（约 1524-1530 行）逐字一样；`Install` 的 `set` 与 `set_console` lambda（约 966-996 行）一样；四个投递尾巴（`DeliverHostWindowEvent` 约 186-191 行、`DeliverHostMessage` 约 266-271 行、`DeliverAppEvent` 约 1247-1252 行、`DrainHostWindow` 约 789-794 行）各写一遍 microtask checkpoint + `FlushUnhandled`；"the startup script is gone" 三处、"the module of the client has no such export" 三处。改法：`MakeFunction(callback)` 一个助手；`Install` 一个 `set(v8::Local<v8::Object>, name, callback)`；`AfterTask(v8::Isolate*)` 一个静态助手（terminating 时不 checkpoint，`HostRuntimeOf()` 为空时只 checkpoint）；两个错误串提 `constexpr char`。`Opened` 与 `PluginsLoaded` 的合流、`TextOf`/`StringOf` 的迁移、三份 `StateError` 的合一是 0209 第 3、4 条，不在此重复。测试：现有用例全绿，无行为变化。

22. 死代码与失真注释：`runtime.cc` 的 `kRuntimeSlot`（约 850-852 行）写入 `SetAlignedPointerInEmbedderDataV2` 但全仓无人读；`HostWindowCall::Kind::kHandle`（`runtime.h` 约 101 行、`runtime.cc` 约 749 行）从未赋值（`open` 走 `open_li_`）；`Runtime::Stop`（约 949-955 行）的注释说 isolate 在 `Stop` 里走，实际 `Stop` 只清 `isolate_` 与 Global，`holder_` 到 `~Runtime` 才释放。`ModuleLoader::Reset`（`module_loader.cc` 约 89-102 行）删 `ImportState` 时 JS 回调仍持其裸指针；当前不触发（`Reset` 在 `Stop` 内，之后不再跑微任务），在注释里写明前提即可。改法：删 embedder data 写入与 `kHandle` 枚举/`switch` case；改 `Stop` 注释为「isolate 仍由 `holder_` 持有到析构，`Stop` 只清引用与指针，此后禁止 `Terminate`」；`Reset` 注释写「只在 `Stop` 调用，此前入口与导入已完成，之后不再有微任务」。审查说的「无人订阅的消息记日志」全仓没有这个实现，这一子项删。测试：编译与现有用例；`grep kRuntimeSlot`、`grep kHandle` 无残留。

23. 两套订阅 id 空间重叠：`host_service.cc` 的 `NextId`（约 29 行，从 1）给窗口订阅、调用与消息；`lifecycle.h` 的 `AppEvents::next_id_`（约 242 行，从 1）给 app 订阅与 ask。`app.off(2)` 会去 `AppEvents` 取消一个恰好 id 为 2 的 app 订阅；`web0:window` 的 `off(2)` 会先查 `msg_sub_li` 再 `HostService::Unsubscribe`，两个空间撞号时调用者以为取消的是另一个。改法：`AppEvents` 的 id 保留高位 `(1ull << 52) | counter`（仍在 JS 安全整数内），与 `HostService` 的 1..2^52-1 不交；`lifecycle.h` 注释写明两个空间与 `off` 的分派。选高位而不引入 client 到 plugin 的反向依赖。测试：`lifecycle_test.cc` 断言 app 订阅与 ask 的 id 都 >= 2^52，`HostService` 的 id 都 < 2^52；跨空间 `off` 是 no-op。

24. 杂项（成立的）：`lifecycle.cc` 的 `ProcessKeepAlive`（约 31-34 行）用 `static KeepAlive`，与仓库其余单例的 `base::NoDestructor` 不一致，改 `base::NoDestructor<KeepAlive>`。`AppEvents::Reset`（约 244-249 行）清订阅不调 `drop`，会漏掉 `HostAppEvent` 里的 V8 Global（测试助手），改成与 `ClearSink` 一样先收集再 drop，注释写明只在测试/无投递时调用。`Runtime::RunEntry` 的拒绝分支（约 1024-1026 行）用 `TextOf` 报错，缺 file:line，改 `Describe(isolate_, context, promise->Result())`。删：审查里的「启动早期 WARNING 可刷屏」（未定位到具体代码）。`ModuleLoader::Reset` 的 UAF 按第 22 条只写注释。测试：lifecycle_test 的 `Reset` 后 drop 计数为订阅数；`--test` 一个顶层 await 拒绝的入口，stderr 有 file:line。

## 三、测试

- `plugin_host_test.cc`（本卡新增）：`RequestClose` 持锁回调不死锁（第 11 条）；`SetUi(nullptr)` 的 `ui_post` drop 投回 context runner 恰好一次、`CheckSubscription` 在 `SetUi(nullptr)` 后拒绝并 drop（第 12 条）；`refuse_post` 下事件/消息/关闭 ask 不泄漏、当场裁决（第 13 条）；cap 只计有效投递槽、4100 任务中 4096 投递、全顺序时新事件照投并记日志（第 14 条）；槽复活投递新状态（第 15、18 条）；关闭决策的回调用例与 deadline 用例分开跑（第 17 条）；`SendToPage` 的在途上限（第 7 条）。
- `lifecycle_test.cc`：app 与 ask 的 id 高位空间、跨空间 `off` no-op（第 23 条）；`Reset` 调用 drop（第 24 条）。
- 端到端 `--test main.js`（沿用 1604 的出口）：`new_window` 接受/拒绝/超时三态（第 1 条）；保活四种组合（第 2 条）；入口抛错无残留窗口、退出码 1（第 3 条）；`on` 省略 `win`、`send`/`onHostMsg` 的 getter 异常、`off` 的非法 id（第 4、5、6 条）；`send` 满载的 `StateError`（第 7 条）；`exit(3)` 在退出流程中仍落 3（第 8 条）；⌘Q 的 `window_all_closed` 先于 `before_quit`（第 9 条）；`app.on([])` 的 TypeError（第 10 条）；超长 channel 的 RangeError（第 19 条）；顶层 await 拒绝的 file:line（第 24 条）。
- 无 `//content` 的 BrowserMainParts 单测目标，第 2、3、8、9 条的 UI 线程路径由上述端到端用例验收，落地记录里写明所用脚本。

## 四、相对参考路径

- ./embed/include/web0_plugin.h
- ./embed/plugin/plugin_host_test.cc
- ./issue/done/16_main_script_capability/1601_host_runtime.md
- ./issue/done/16_main_script_capability/1604_startup_lifecycle.md
- ./issue/done/16_main_script_capability/1605_perf_rule.md
- ./issue/todo/02_embed_core_mac/0209_client_core_review.md
- ./issue/todo/13_window_tray_host/1307_window_tray_review.md

## 五、验收标准与执行命令

- `bun script/build.js web0:web0 web0:web0_plugin_host_test` 通过；`web0_plugin_host_test` 全绿（`lifecycle_test.cc` 是它的源文件之一）。
- 端到端 `--test` 用例全过（第 三 节列出的脚本），日志顺序与退出码符合各自条目。
- `./test.sh` 与 `./sh/clippy.sh` 通过；默认构建零告警。
- `bun tool/issuePlanCheck.js`、`bun tool/issueRefCheck.js`、`bun tool/featureMatrixCheck.js` 0 错误。

### 甄别记录

- 收（runtime_msg.md）：P1-1（第 1 条）、P2-2（第 2 条）、P2-3（第 3 条）、P2-4（第 4 条）、P2-5（第 5 条）、P2-6（第 6 条）、P2-7（第 7 条）、P3-8（第 19 条，删去「先序列化再判长」一半）、P3-10（第 10 条）、P3-11（第 21 条，去掉 0209 的 TextOf/StringOf 与 Opened/PluginsLoaded）、P3-12（第 22 条，删去找不到的「无人订阅的消息记日志」）、P3-13（第 23 条）、P3-14（第 8 条）、P3-15（第 9 条）、P3-16（第 22 条的注释一半）、P3-18（第 20 条）、P3-19（第 12 条）、P3-20（第 24 条，保留三项、删「早期 WARNING 刷屏」一项）。
- 收（plugin_host.md）：P1-2（第 14 条，取「有效投递槽」方案并改名）、P2-3（第 15 条）、P2-4（第 11 条）、P2-5/6/7（第 12 条，含三段 `ui_call` 取消块与 `DropOnRunner` 的重复清理）、P2-9/10（第 17、18 条）、P3-14/15（第 13 条）、P3-16/17（第 14 条的注释与常量）、P3-18（第 12 条的重复块清理）、P3-19（第 16 条，只补日志、不建有序容器）。
- 删（不成立/不值得/已有卡）：
  - runtime_msg P3-9（null 当无值）：`send`/`postHost` 的注释已写明「没写值就没有字节，对端读 undefined」，两端一致；改语义没有收益。
  - runtime_msg P3-16（ModuleLoader::Reset 的 UAF）：`Reset` 只在 `Stop` 内、之后不再跑微任务，当前不可触发；只加注释（第 22 条），不引入弱引用/延迟释放。
  - runtime_msg P3-17（每条消息新建窗口句柄）：句柄是不透明对象，设计上不承诺 `===`；缓存要跟 GC 生命周期，收益是每条消息一个对象，判不值得。
  - runtime_msg P3-20 的「启动早期 WARNING 刷屏」：未定位到具体代码，删；P3-12 的「无人订阅的消息记日志」：全仓没有该实现，删。
  - plugin_host P3-19 的「维护按序号排序的活跃槽容器」：cap 只在异常路径命中，O(订阅数) 扫描足够；只补 context 日志。
  - 快速调用、V8 测试台、derive 的条目（plugin_host P1-1、P2-8、P2-11/12/13、P3-20/21/22/23/24/25/26/27）归 0311，本卡不重复。
  - 窗口层（min/max、set 逐边、is_closing、parent、max_size、fullscreen、半透明、boundsSet）归 1307，本卡不重复；本卡与 1307 在 `runtime.cc` 的 `set`/`boundsSet` 分支上不重叠，那两个分支由 1307 改。
- 改判：
  - plugin_host P1-2：不采用「丢弃时立即递减、tombstone 不递减」的字面方案（会漏算复活），改为「`in_flight` 计全部已投任务、`dropped` 计其中不会投递的槽，上限看两者之差；复活与 tombstone 跑完各减 `dropped`；无槽可丢时记日志」。
  - plugin_host P3-16 的「两份 kEventKindCount 合并并 static_assert」：并入第 14 条的常量改名与派生，不单独立条。
  - 目标文件：加 `browser_main_parts.h`（`MaybeExitOnIdle` 与 `DeliverAllWindowsClosed` 的声明）与 `lifecycle_test.cc`（第 23、24 条的测试）；`module_loader.cc` 只改注释（第 22 条）。
