# 1808 客户端 runtime.cc 与 window_mgr.cc 平行红黑树收敛及职责拆分

目标包: `embed/client`
目标文件: `embed/client/host/runtime.h`, `embed/client/host/runtime.cc`, `embed/client/host/runtime_app_event.cc`, `embed/client/host/runtime_builtin.cc`, `embed/client/host/runtime_app.cc`, `embed/client/window_mgr.h`, `embed/client/window_mgr.cc`, `embed/client/browser_main_parts.h`, `embed/client/browser_main_parts.cc`, `embed/BUILD.gn`
前置依赖: 1705, 1706, 1707, 1805

## 一、闭环目标

清理 `embed/client` 中“同一 ID 拆成多张平行 `std::map`”的反模式（缓存不友好、状态易漂移、单次操作多次 $O(\log N)$ 查找），并拆分 1239 行的 `host/runtime.cc`。

## 二、核心设计与规范要求

1. **收敛 `host/runtime.h` 的 4 张平行定时器表并拆 `runtime.cc`**
   - `timeout_li_`、`interval_li_`、`timeout_timer_li_`、`interval_timer_li_` 四张以同一 timer id 为键的 `std::map` 合并成 `absl::flat_hash_map<int, TimerEntry>`，`TimerEntry { Call call; bool interval; std::variant<base::OneShotTimer, base::RepeatingTimer> timer; }`；`FireTimeout`/`FireInterval`/`ClearTimer`/`SetTimeout`/`ClearTimeout`/`SetInterval`/`ClearInterval` 各只查一次表。
   - `plugin_li_`、`plugin_wait_li_` 改 `absl::flat_hash_map`，`plugin_allow_li_` 改 `absl::flat_hash_set`。
   - `runtime.cc` 按职责拆成四个编译单元：`runtime.cc`（`Start`/`Stop`/`Terminate`/`Install`/`RunEntry`/`Done`/`Say`/`Report`/`MakeFunction` 与 `AfterTask`/`HostAppEventMarker`/`DropHostAppEvent`/`Describe`）、`runtime_app_event.cc`（`DeliverAppEvent`/`ReportError`/`FlushUnhandled`/`OnPromiseReject`/`CallWith`）、`runtime_builtin.cc`（`FireTimeout`/`FireInterval`/`ClearTimer`/`SetTimeout`/`SetInterval`/`ClearTimeout`/`ClearInterval`/`QueueMicrotask`/`ConsoleInfo`/`ConsoleWarn`/`ConsoleError`）、`runtime_app.cc`（`AppExportOf`/`AppName`/`AppLoadPlugin`/`AppAllow`/`AppKeepAlive`/`AppExit`/`AppOn`/`AppOff` 与 `MakeArgLi`）。
   - `embed/BUILD.gn` 的 `source_set("host_runtime")` 源文件列表同步，并给 `client_core`/`host_runtime`/`web0_client` 加 `//third_party/abseil-cpp`。
2. **收敛 `window_mgr.h` 的平行窗口表**
   - `window_li_`（`std::map<int64_t, std::unique_ptr<Window>>`）与 `pending_frame_li_`（`std::map<int64_t, PendingFrame>`）改 `absl::flat_hash_map`；`PendingFrame` 内联进 `Window`（`std::optional<PendingFrame>`），关窗即随 `Window` 释放，不再有第二张表要清。
   - `frame_li_`（`std::map<std::pair<uint64_t, uint64_t>, int64_t>`）改 `absl::flat_hash_map<FrameKey, int64_t>`。
   - `move_li_`/`bounds_li_` 已是 P17 `delivery.h` 的 `WriteQueue<…>`（一次写合并），**不再改**；本卡只保证 `SetBounds`/`MoveTo` 仍走同一个 `WriteQueue`。
3. **收敛 `browser_main_parts.h` 的平行 ask/timer 表**
   - `new_window_timer_li_` 与 `new_window_ask_li_` 合并为 `absl::flat_hash_map<uint64_t, NewWindowAsk>`，`NewWindowAsk` 内联 `std::unique_ptr<base::OneShotTimer>`；超时或应答后单次 `erase` 原子清理。

## 三、测试

- `embed/client/host/runtime_test.cc`：`setTimeout`/`setInterval`/`clearTimeout`/`clearInterval`，含“定时器回调里再建定时器”与“同一 id 先 clear 再触发”两条竞态。
- 客户端集成：多窗口并发创建/移动/改尺寸/关闭；`new_window` 超时与应答各一条。
- `embed/plugin/plugin_host_test.cc` 与 `web0_client_test` 全绿（`NewWindowAsk` 与窗口表在两条链路上共用）。

## 四、相对参考路径

- `./embed/client/host/runtime.h`
- `./embed/client/host/runtime.cc`
- `./embed/client/host/runtime_test.cc`
- `./embed/client/window_mgr.h`
- `./embed/client/window_mgr.cc`
- `./embed/client/browser_main_parts.h`
- `./embed/client/browser_main_parts.cc`
- `./embed/plugin/delivery.h`

## 五、验收标准与执行命令

- `grep -n 'timeout_timer_li_\|interval_timer_li_\|pending_frame_li_\|new_window_timer_li_\|new_window_ask_li_' embed/client/` 无输出。
- `grep -n 'std::map' embed/client/host/runtime.h embed/client/window_mgr.h embed/client/browser_main_parts.h` 无输出。
- `wc -l embed/client/host/runtime.cc embed/client/host/runtime_app_event.cc embed/client/host/runtime_builtin.cc embed/client/host/runtime_app.cc` 每项 < 650。
- 命令：`bun script/build.js web0:web0_client_test web0:web0_host_test` 后跑两个测试二进制、`bun script/build.js web0:web0`、`./test.sh`、`gn check //web0:web0_client`。

### 甄别记录（2026-12-13）

- 分类 **A**：`embed/client` 的 macOS 构建与 `web0_client_test`/`web0_host_test` 在本机可增量验证。
- 核验成立：`runtime.h:202-211` 仍是 `timeout_li_`/`interval_li_`/`timeout_timer_li_`/`interval_timer_li_` 四张 `std::map`，另有 `plugin_li_`/`plugin_allow_li_`/`plugin_wait_li_`；`runtime.cc` 1239 行，`FireTimeout`/`FireInterval`/`ClearTimer` 与 `App*` 两族各成一段。
- 核验成立：`window_mgr.h` 的 `window_li_`(`:273`)、`frame_li_`(`:275`)、`pending_frame_li_`(`:277`)；`browser_main_parts.h` 的 `new_window_timer_li_`/`new_window_ask_li_`(`:194-195`)。
- 改写：审计说 `window_mgr.h` 有“`window_li_`/`pending_frame_li_`/`move_li_`/`bounds_li_` 4 张 `std::map` + `frame_li_`”——`move_li_`/`bounds_li_` 现在是 `WriteQueue<gfx::Point>`/`WriteQueue\<gfx::Rect>`(`:280-281`)，由 P17 `delivery.h` 的 `WriteQueue` 做单次写合并，不再是按 id 的 `std::map`；本卡只收 `window_li_`/`pending_frame_li_`/`frame_li_` 三张。
- **删除**：审计把 `module_loader.h` 的 `cache_`/`evaluating_` 列进本卡。`2102` 的整卡目标就是 “`ModuleLoader` 扁平化为 `absl::flat_hash_map` 并消除 `ResolveUrl` 双重往返”，本卡改同一处会白做；已从目标文件移除。
- **删除**：审计第 4 条“去掉内部调用链上层层静默 `if (!ptr) return;`，改用 `CHECK`”。`window_mgr.cc` 的 `if (!window)`/`if (!FindLive(id))` 是页面传进来的**过期窗口 id**（JS 侧还能调用 `close` 之后的窗口），是正常输入而不是不变量违背，换成 `CHECK` 会把用户输入变成崩溃；`if (!capabilities_.move)` 之类是能力门。整条删除，不做。
- 改写：审计说 `runtime.cc` 拆成“主脚本启动/关闭 + runtime_timers.cc”两片、单片 650 行内。实测 `Start`…`CallWith` 就占 717 行（`DeliverAppEvent` 一族到 `:717`），两片切不开；改为 `runtime.cc`/`runtime_app_event.cc`/`runtime_builtin.cc`/`runtime_app.cc` 四片，按符号清单切。
- 改写：`browser_main_parts.h` 的行号从 `168-169` 漂到 `194-195`，已改符号定位。
- 文件重叠（先后）：本卡早于 `2001`/`2005`（都改 `runtime.h`/`runtime.cc`）、`2005`/`2006`（`browser_main_parts.cc`）、`2102`（`module_loader`）、`2005`（`window_mgr.cc`）。`1805` 只改 `embed/plugin`，与本卡无同文件，仅作为 `WindowOp`/`WriteQueue` 前提被依赖。
