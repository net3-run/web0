# 2505 HostService：表扁平化、O(1) 路由与批量取调用

目标包: embed/plugin
目标文件: ./embed/plugin/host_service.h, ./embed/plugin/host_service.cc, ./embed/plugin/grant_table.cc, ./embed/plugin/plugin_host_test.cc, ./embed/plugin/plugin_builtin_bridge.cc
前置依赖: 1805, 2401

## 一、闭环目标

`HostService` 是窗口操作、事件发布、订阅、保活与消息通道共用的服务，它的六张表与 `grant_table` 的 `GrantLi` 都还是红黑树。一条 page 到 script 的消息全路径取五次 `lock_`，其中两次在锁内做线性扫描；`DrainBuiltinCalls` 对每个在途 token 各取一次锁。1805 把这批表让给了后来撤销的 1903，不做的理由已经消失。

## 二、核心设计与规范要求

1. 六张表与 `GrantLi` 改 `absl::flat_hash_map`，`GrantLi` 的键用 `absl::Hash`。`Call::state` 的全部读写都在 `lock_` 之下，原子降成普通枚举字段，它也是 `Call` 不可移动、只能用节点容器的唯一原因。
2. 路由索引：`RegisterContext` 与 `UnregisterContext` 维护宿主上下文的 id 与「token 对到上下文 id」的映射，`PostHostMessage` 与 `DeliverToPage` 的 `std::find_if` 改成查表。`RouteHostMessage` 里找消息与读 `ui_` 合成一个临界区。每条消息取锁五次降到三次，扫描两次降到零。
3. 批量入口 `TakeReadyCalls`：一个临界区里按 token 列表完成全部查找与摘除，未就绪的跳过。`DrainBuiltinCalls` 与 SDK 慢路径的 `CallTake` 复用，每次 drain 取锁 N 加一次降到一次。
4. 关停顺序：扁平容器无序，`CancelLocked` 的唤醒与释放不再按 id 升序。逐条确认没有顺序依赖后写进注释，测试里若有按顺序的断言改成按集合。

## 三、测试

- `web0_plugin_host_test` 全绿。新增：注销宿主上下文后 `PostHostMessage` 仍 fail-closed（`APageMessageAfterTheHostWentIsRefusedUntilItIsBack`，并断言重注册后恢复投递）；并发 100 个 op 完成后一次 drain 全部取回（`OneDrainTakesAHundredConcurrentOps`，token 断言按集合）；关停时页面索引随 `CancelLocked` 清空（`AShutdownClearsTheIndexOfThePages`）；同一 frame token 的多个活上下文按注册顺序路由（`TheEarliestPageOfATokenTakesTheSend`）。
- 稳定性验证：`web0_plugin_host_test --gtest_repeat=30` 连跑 30 轮零失败。

## 四、相对参考路径

- ./embed/plugin/host_service.h:323
- ./embed/plugin/host_service.h:518
- ./embed/plugin/host_service.cc:545
- ./embed/plugin/host_service.cc:874
- ./embed/plugin/host_service.cc:965
- ./embed/plugin/env_host.cc:361
- ./embed/plugin/plugin_builtin_bridge.cc:380
- ./embed/plugin/grant_table.cc:30

## 五、验收标准与执行命令

- `grep -n 'std::map' embed/plugin/host_service.h embed/plugin/grant_table.cc` 无输出。
- `bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_host_test web0:web0_plugin_v8_test web0:web0_client_test`，四个测试二进制在 `engine/out/<构建键>/` 下直接跑全绿；`web0_plugin_host_test --gtest_repeat=30` 零失败。
- `web0.app` 冒烟 `--test /tmp/web0_smoke.js` 退出 0；`embed/test/host_dylib.sh engine/out/<构建键>` 退出 0（引擎 dylib 形态的宿主）。
- `RUSTC_WRAPPER= ./test.sh`、`RUSTC_WRAPPER= ./sh/clippy.sh` 全绿。
- `(cd engine/src && buildtools/mac/gn check ../out/<构建键> //web0:web0_client)` OK；`bun patch.js --check` 25/25；`bun tool/issuePlanCheck.js`、`bun tool/issueRefCheck.js`、`bun tool/featureMatrixCheck.js` 0 错误。

### 实现记录（2026-12-17）

#### 动手前核对：`Call::state` 读写点

前提「`state` 的全部读写都在 `lock_` 之下」成立，全部四处（改动前行号）：

- `CancelLocked`：`compare_exchange_strong(kPending→kDone)`（旧 host_service.cc:176-177）——调用方 `SetUi`（旧 :100）与 `UnregisterContext`（旧 :333）持 `AutoLock`，声明处契约「`lock_` is held」。
- `TakeCall`：`state.load(acquire)`（旧 :492）——本函数 `AutoLock`（旧 :483）。
- `CancelCall`：`compare_exchange_strong(kPending→kCancelled)`（旧 :514-515）——本函数 `AutoLock`（旧 :508）。
- `Complete`：`compare_exchange_strong(kPending→kDone)`（旧 :580-581）——本函数 `AutoLock`（旧 :573）。

`UiCall::state`（旧 :73、:161-163、:613、:631）是上下文线程与 UI 线程两侧的仲裁，保持原子，不在本卡范围。

#### 改动

- 六张表（`context_li_`、`keep_alive_li_`、`call_li_`、`close_li_`、`msg_li_`、`send_li_`）与 `GrantLi` 改 `absl::flat_hash_map`；`GrantLi` 键 `std::pair<uint64_t,uint64_t>` 用默认 `absl::Hash`；`std::erase_if` 改 `absl::erase_if`；扁平表单元素 `erase` 返回 void，`CancelLocked` 的遍历改用 `erase(it++)`。
- `Call::state` 原子降普通枚举；顺带删除 `kCancelled` 状态：它只在 `CancelCall` 里写入、与摘除同一临界区，无观察者可读到，`TakeCall` 的 `kCancelled` 分支是死代码。
- 路由索引：`host_id_`（单个 id，注册过有 deliverer 与 sequence 的启动脚本）与 `page_li_`（token 对 → 按注册顺序的页面上下文 id 列表）由 `RegisterContext`（:279-299）维护、`CancelLocked` 尾部（:253-258）摘除、关停 `all` 分支（:240-241）清空；`PostHostMessage`（:835-839）与 `DeliverToPage`（:976-995）改查表。kind/deliverer/runner 注册后不变，索引条目对上下文一生精确。`page_li_` 的值是列表：frame token 是顶层框架的 token，同源子框也以它注册（`embed/client/renderer/plugin_frame_observer.cc:66-79`），一个 token 对应多个活上下文，按注册顺序路由。
- `RouteHostMessage` 重排：找消息、读 `ui_`、校验接收方、提取 runner 合成一个临界区（:885），`SenderOf` 在锁外；解析出的窗口以 `HostSender` 随投递任务走，`PendingHostMessage` 的 `window_id`/`generation` 字段删除（`DeliverHostMessage` 签名加 `HostSender`，头文件 :469）。
- 批量入口 `TakeReadyCalls(context, span)`（:545）：一个临界区完成全部查找与摘除，未就绪的跳过；服务不持有的 token 与外域 token 按单次 take 语义回报 `ERR_CLOSED`/`ERR_ARG`（drain 用它 settle 已取消的 promise）；同一 token 在列表里出现两次只取一次，第二个名字回报 closed（头文件 :197-198）。复用方：`DrainBuiltinCalls`（plugin_builtin_bridge.cc:380）、SDK 慢路径 `CallTake`（env_host.cc:361）、测试用 `TakeCall`（:527，单 token 委托）。C ABI 零改动：`web0_plugin.h` 与宿主表 `plugin_env.cc` 未动。

#### 锁与扫描的逐条计数（改动后行号）

page→script 一条消息全路径取锁三次（改前五次）：

- `PostHostMessage`：`lock_` 一次（host_service.cc:826，含预算、入表与投递计划）。
- `RouteHostMessage`：`lock_` 一次（:885，找消息 + 读 `ui_` + 校验接收方 + 提取 runner；`SenderOf` 在锁外）。改前是三处：找消息（旧 :811）、`CurrentUi`（旧 :818）、投递前回查并写回（旧 :826）。
- `DeliverHostMessage`：`lock_` 一次（:930，取走消息并摘除）。

第二把锁只出现在两条拒绝路径：解析出 window 0（:906）、序列拒绝投递（:917），均非常态。script→page 方向：`SendToPage`（:1026）+ `RunSendOnUi`（:1067）+ `DeliverToPage`（:975）= 三次。线性扫描：改前 `PostHostMessage` 与 `DeliverToPage` 各一次 `std::find_if`，改后为 `host_id_`/`page_li_` 查表，两次归零。drain：`DrainBuiltinCalls` 每 drain 取锁一次（改前每个在途 token 一次）。

#### `Call` 引用稳定性审计

结论：没有任何 `Call` 的指针或引用跨插入存活，按值入扁平表安全——

- `AddCallLocked`：`call_li_[token]` 的引用只在插入后立即填充（同一临界区）。
- `TakeCall`/`CancelCall`/`Complete`：`find` 后的引用在同一临界区内读完即擦。
- `CancelLocked`：遍历中只有 erase 与出参写入，无插入。
- `PostUiTask`：插入后立即写 `ui` 成员。
- 跨线程交接只有 token（值拷贝）与 `shared_ptr<UiCall>`；waker 是 POD 拷贝；`Complete`/`RunOpOnUi` 以 token 绑定，不持 `Call` 指针。
- `PlanToUiLocked` 的 `PostToUi`/`OnUiThread` 在持锁期间无重入：任务进队列，不内联执行。

因此 `Call` 不再需要节点容器，`flat_hash_map<uint64_t, Call>` 扩容搬移可接受（成员全可移动），理由记在 `Call` 的头文件注释。

#### 关停顺序

扁平表无序，逐条确认无顺序依赖：`CancelLocked` 的每个条目自足取消，收集物（唤醒、数据释放、ask 裁决）各自只被其消费者按 id 读一条——waker 只是按上下文投一次 drain 任务，drain 按 token 全量取回，唤醒先后不改变结果；订阅先收集 id 再逐条取消，互不引用；消息与发送的 `erase_if` 逐条独立；close ask 逐个 `Decide`，`Finish` 里每个回答只关自己的窗口。真正的顺序约束只有「`closed` 事件先于订阅移除」，那是同一 runner 上的任务顺序，与表的次序无关。结论已写入 `CancelLocked` 注释；新增用例对 token 集合排序后断言（`OneDrainTakesAHundredConcurrentOps`），全仓无按 id 升序的取消断言需要改。

#### 修订（只读审查后的第 1 条与两处小改）

- `page_li_` 的值从单个 id 改为按注册顺序的 id 列表：frame token 是顶层框架的 token，同源子框以它注册自己的 kPage 上下文（`embed/client/renderer/plugin_frame_observer.cc:66-79`），一个 token 对应多个活上下文。改前 `std::find_if` 在按 id 升序的表上确定性选中 id 最小者，即最早注册者，`embed/client/window.cc:190` 的意图正是主框；初版 `page_li_[key] = id` 让后注册的子框覆盖主框、注销时按 token 对整条擦掉，主框的路由静默丢失，是行为回归。改后：注册 `push_back`（:297），注销只摘自己的 id、列表空了才擦键（:253-258），查找取最早注册且活着的一条，已死名字在这次查找里摘除（:976-995），与改前 `find_if` 的匹配条件（kind、runner、token、alive）逐项对齐。用例 `TheEarliestPageOfATokenTakesTheSend` 先加、在初版代码上确认会挂（消息投给后注册的子框：`fx.page_runner` 0 个任务、`subframe_runner` 1 个，exit 1），改后通过。
- `host_li_` 收成单个 `uint64_t host_id_`（头文件 :518）：所有注册点都保证同一时刻至多一个宿主——生产侧唯一的 kHost 注册在 `embed/client/host/runtime.cc:186`，dev 重载的 `Rebuild` 在 `Start()` 前先 `Stop()`（runtime.cc:237 `plugin_context_.reset()`，其 `Close` 内 `UnregisterContext`）；测试侧 `RegisterHost` 注册前先注销旧的，`Bench` 析构 `Release()`→`Close()`→注销。注册写 `host_id_ = id`（:292），注销 `if (host_id_ == id) host_id_ = 0`（:261-262），关停清零（:240），比集合少一层不定序的选取。
- `TakeReadyCalls` 的注释补上重复 token 的语义：同一 token 只取一次，第二个名字回报 closed（头文件 :197-198）。
- 收尾（复审）：`AllocId` 挪进 `RegisterContext` 的锁内（:284；无锁的 relaxed `fetch_add`，锁前无别的 id 依赖），「列表顺序 = id 顺序」自此无条件成立，`page_li_` 的「earliest registration first」在任何并发形态下都与改前「id 最小者」严格一致。
- 行为差异（有意）：改前 `find_if` 命中唯一条目后只对它做 alive 检查，id 最小的候选正处关闭窗口即整体拒绝投递；新查找跳过不活的名字，投给同 token 下一条活着的上下文。窗口毫秒级、关闭完成后两边一致，新行为是想要的——关闭进行中同 token 还有活着的上下文，消息不该静默丢失。

#### 测试与门禁

- 新增四个用例：`OneDrainTakesAHundredConcurrentOps`（4 线程 × 25 op 并发启动，全部完成后一次 drain 取回 100 个，token 排序断言；二次 drain 全 `ERR_CLOSED`）、`APageMessageAfterTheHostWentIsRefusedUntilItIsBack`、`AShutdownClearsTheIndexOfThePages`、`TheEarliestPageOfATokenTakesTheSend`（同 token 的主框与子框：投给最早注册者；后注册者注销路由照常；再注册者不夺路由；最早者注销改投剩者；全注销 fail-closed）。
- `grep -n 'std::map' embed/plugin/host_service.h embed/plugin/grant_table.cc` 无输出。
- `bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_host_test web0:web0_plugin_v8_test web0:web0_client_test` 退出 0；`web0_plugin_host_test`（143 例）、`web0_host_test`（22 例）、`web0_plugin_v8_test`（34 例）、`web0_client_test`（12 例）退出码均 0。
- `web0_plugin_host_test --gtest_repeat=30` 退出 0：4290 = 143×30 轮，FAILED 0。
- `web0.app --test /tmp/web0_smoke.js` 退出 0；`embed/test/host_dylib.sh engine/out/160.0.8195.35-aarch64-apple-darwin-9b9d4e316b28` 退出 0。
- `RUSTC_WRAPPER= ./test.sh` 退出 0（341 过）；`RUSTC_WRAPPER= ./sh/clippy.sh` 退出 0，`grep -c '^warning'` 为 0。
- `gn check //web0:web0_client` OK；`bun patch.js --check` 25/25；三校验 0 错误。构建日志对本卡改过的五个文件零警告。
