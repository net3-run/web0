# 1706 投递、预算、ask 与 context 合一

目标包: embed
目标文件: ./embed/plugin/delivery.h, ./embed/plugin/delivery.cc, ./embed/plugin/host_service.h, ./embed/plugin/host_service.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_context.cc, ./embed/client/lifecycle.h, ./embed/client/lifecycle.cc, ./embed/client/window_write.h, ./embed/client/window_mgr.h, ./embed/client/window_mgr.cc, ./embed/client/host_service_ui.h, ./embed/client/host_service_ui.cc, ./embed/client/browser_main_parts.cc, ./embed/plugin/plugin_host_test.cc, ./embed/BUILD.gn
前置依赖: 1702, 1703

## 一、闭环目标

窗口事件、app 事件、内置调用与 host 消息共用一套投递原语：每 context 的合并写与在途预算、一次遍历的订阅投递、一个 ask 状态机、一个 context 记录。`AppEvents` 与 `HostService` 不再各有一套 `Subscribe/Unsubscribe/Deliver/alive/runner/dispatch`；`PendingAsk` 与 `CloseRequest` 不再各写一次“首个裁决 + 2 秒超时 + pending 计数”；`PluginContext` 的 `closed_`/`alive_`/`self=nullptr` 与 `HostService::Context::alive` 合成一个 `ContextRecord`。`SendToPage` 的在途计数用 RAII ticket 回退，`SetUi(nullptr)` 后不再留下计数尾巴；UI 直跑快路径建立在“锁内只登记、锁外执行”上，不在持锁时内联。

## 二、核心设计与规范要求

1. `embed/plugin/delivery.h/.cc` 是投递原语：
   - `DeliveryBudget`：每 context 一个，字段 `in_flight`/`dropped`，`TryReserve()` 返回 `Ticket`（析构时回退，或 `Dropped()` 标记被丢）；上限 `kEventDeliverMax` 一处。`HostService::Context::in_flight/dropped` 与事件 channel 的 `cap_dropped` 计数改用它。
   - `CoalescedWrite<T>`：从 `client/window_write.h` 移入，`Add(value, done)`、`TakeWaiters()`、`Answer(waiters, ok, bounds)` 不变；`WindowManager::FlushMove`/`FlushBounds` 合并为 `WriteQueue<T>::Flush(id, apply)`，`move_li_`/`bounds_li_` 两个 map 保留类型不同但共用模板。`client/window_write.h` 删除。
   - `EventSink`：`{runner, alive, dispatch, deliver}`，`AppEvents` 的 `AppEventSink` 与 `HostContext` 的 `runner/dispatch/deliver` 共用一个；`SendOnSink(sink, payload)` 负责“按 runner 投递 + 关停时丢弃”。
   - `EventHub<Payload>`：`Subscribe(mask, cb)`、`Unsubscribe(id)`、`Publish(payload, done) -> bool`；`Publish` 一次遍历订阅表，返回是否有人听，替代 `AppEvents::HasSubscriber` + `Deliver` 的两次遍历。`AppEvents` 与 `HostService` 的窗口订阅各持一个实例，窗口事件特有的 merge channel 仍由 `HostService` 包一层。
2. `PendingAsk` 升级为一个状态机：`{state, pending, prevented, decided, done}`，`Answer(open)`、`Prevent()`、`Timeout()`、`Done()`、`State()`；`HostService::CloseRequest` 与 `AppEvents` 的 ask 表都用它。`kAskTimeout = base::Seconds(2)` 只在 `delivery.h` 定义，`host_service.cc:1467`、`browser_main_parts.cc:511`、`:610` 引用它。`AppEvents::OpenAsk/AnswerAsk/TimeoutAsk/AskState/CloseAsk` 保留为薄包装，内部走同一 `AskTable`。
3. `ContextRecord`：`{id, kind, origin, token_hi/lo, runner, state, sink, budget, host_api}`。`HostService::Context` 与 `PluginContext` 的 `host_id_`/`kind_`/`token_*`/`runner_`/`alive_`/`closed_` 合成一份；`ContextState` 用 `std::atomic<bool> alive` + `bool closed`（只在 runner 上写），删除 `self=nullptr` 的第三套生命令牌。`HostService::BeginLocked` 只读 `ContextRecord`；`PluginContext` 持 `shared_ptr<ContextRecord>`。
4. `SendToPage` 计数修复：`HostService` 增加 `std::map<uint64_t, SendTicket> send_li_`（或 `DeliveryBudget::Ticket` 列表），`SendToPage` 在锁内 `TryReserve` 并登记，`PostToUiLocked` 失败或 `SetUi(nullptr)` 时 `CancelSendLocked` 回退；`RunSendOnUi` 取走 ticket 后回退。`SetUi(nullptr)` 显式 `send_in_flight_ = 0` 且清空 `send_li_`，新增 `SendCount()` 测试访问器，回归“Stop 后计数为 0”。
5. UI 直跑快路径的前提：`HostService::PostToUiLocked` 目前在 `lock_` 内调用 `ui->PostToUi`；直接内联会重入 `HostService` 的 `base::Lock` 死锁。改法是把“登记 + 决定在哪执行”放在锁内，执行放在锁外：`PostToUiLocked` 返回一个 `TaskPlan{inline, closure}`，调用方在释放 `lock_` 后 `RunTaskPlan`；`HostServiceUi::PostToUi` 只在 `content::BrowserThread::CurrentlyOn(UI)` 且调用方保证不持锁时直跑，否则 `PostTask`。`RunSendOnUi`/`RunOpOnUi`/`RunCloseEvent` 都经这一条路径，少一次 task 跳转且不改变线程语义。
6. 取消尾巴统一：`CancelContextLocked(id)` 一处遍历 `call_li_`/`subscription_li_`/`msg_li_`/`send_li_`/ask，把回调数据通过 `DropOnRunner` 投回各自 runner；`UnregisterContext`、`SetUi(nullptr)`、`PluginContext::Close`、`WindowManager::OnWindowClosed`、`HostService::SubscriptionChecked`/`Unsubscribe` 都调它。删除 `SetUi(nullptr)` 里四段重复循环、`CloseSubscription` 的单独尾巴、`WindowManager::OnWindowClosed` 的 move/bounds 清理分支（改 `WriteQueue::Cancel(id)`）。
7. `HostService` 的 `msg_li_` 与 `send_li_` 计数都用 `DeliveryBudget`；`AppEvents::Unsubscribe` 的 drop 也走 `DropOnRunner`，与 `HostService::Unsubscribe` 一致。`Subscription` 的 `dropped` 标志与 `ContextRecord` 的 `closed` 不再各存一份。
8. 不做的防御式内容：不引入 `WeakPtr<HostUi>`、不把 `WindowManager` 的 `weak_factory_` 与 `HostServiceUi` 的 `WrapRefCounted` 强行统一；`SetUi(nullptr)` + `Stop()` 是唯一关停契约，投递路径不做额外弱指针检查。

## 三、测试

- `web0_plugin_host_test`：事件预算（4096 上限、合并 channel、丢最旧）改 `DeliveryBudget` 后行为不变；close ask 2 秒超时、首个 prevent 胜出；`SendToPage` 在 `SetUi(nullptr)` 后 `SendCount()==0`；`PostToUi` 直跑只发生在 UI 线程且不持锁（测试用 fake UI 的线程检查）。
- `lifecycle_test`：`PendingAsk` 的 answer/timeout/prevent 组合；`AppEvents` 与 `HostService` 的 ask 共用后 id 不串。
- `web0_client_test`：`WriteQueue` 合并写、`SetBounds`/`MoveTo` 的 waiters 各执行一次；窗口关闭取消队列。
- 命令：`bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_host_test web0:web0_client_test`、`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

## 四、相对参考路径

- `./embed/plugin/host_service.cc`
- `./embed/client/lifecycle.cc`
- `./embed/client/window_write.h`
- `./embed/client/host_service_ui.cc`
- `./engine/src/base/synchronization/lock.h`
- `./engine/src/base/task/sequenced_task_runner.h`

## 五、验收标准与执行命令

- `delivery.h` 承载 `DeliveryBudget`/`CoalescedWrite`/`EventSink`/`EventHub`/`PendingAsk`/`ContextRecord`；`AppEvents` 与 `HostService` 不再各写订阅/投递骨架。
- `kAskTimeout` 一处；`ContextRecord` 一处；`SendToPage` 计数 RAII；`SetUi(nullptr)` 后计数为 0。
- `PostToUiLocked` 不再持锁执行任务；UI 直跑只在锁外发生。
- 取消尾巴统一到 `CancelContextLocked`/`DropOnRunner`；`window_write.h` 删除。
- 命令：`bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_host_test web0:web0_client_test`、`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

### 甄别记录

- 核验成立：`AppEvents`（`lifecycle.h:176`）与 `HostService`（`host_service.h:349`）各有一套 `Subscribe/Unsubscribe/Deliver`、`runner/alive/dispatch/deliver`；`PendingAsk`（`lifecycle.h:66`）与 `CloseRequest`（`host_service.h:531`）各写一次首个裁决/超时/pending；2 秒常量在 `host_service.cc:1467`、`browser_main_parts.cc:511/610` 三处。
- 核验成立：`PluginContext` 的 `closed_`/`alive_`/`self=nullptr` 与 `HostService::Context::alive` 是三套生命令牌；`HostService::Context` 的 `in_flight`/`dropped` 就是每 context 预算；`SendToPage` 的 `send_in_flight_` 只在 `RunSendOnUi` 递减，`SetUi(nullptr)` 不取消已投递但未运行的 send task，计数会留尾。
- 改写：审计说“PostToUi 加已在 UI 线程直跑快路径”。当前 `PostToUiLocked` 在 `lock_` 内调用 `ui->PostToUi`，直接内联会重入 `HostService` 的锁死锁；本卡把它改成“锁内只登记执行计划、锁外执行”，直跑只在不持锁时发生。这是对审计条目的修正，不是照抄。
- 改写：审计说“AppEvents 与 HostService 的订阅/问询重复”。订阅/投递骨架确实两套；`HasSubscriber` + `Deliver` 是两次锁内遍历，本卡用 `EventHub::Publish` 返回 bool 合成一次，不改事件语义。
- 删改：审计建议 `HostService` 裸 `HostUi*` 改 weak/scoped_refptr、两种保活策略统一 WeakPtr；这是防御式补丁，本卡明确不做（见 1704 甄别）。
