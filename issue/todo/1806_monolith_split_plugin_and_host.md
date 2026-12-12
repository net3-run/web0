# 1806 拆分巨型单文件 plugin_context.cc、plugin_env.cc 与 sdk/plugin/host.rs

目标包: `embed/plugin`, `embed/BUILD.gn`, `crate/sdk/plugin`
目标文件: `embed/plugin/plugin_context.cc`, `embed/plugin/plugin_builtin_value.cc`, `embed/plugin/plugin_builtin_bridge.cc`, `embed/plugin/plugin_builtin_call.cc`, `embed/plugin/plugin_dispatch.cc`, `embed/plugin/plugin_future.cc`, `embed/plugin/plugin_env.cc`, `embed/plugin/env_value.cc`, `embed/plugin/env_handle.cc`, `embed/plugin/env_buffer.cc`, `embed/plugin/env_host.cc`, `embed/plugin/env_channel.cc`, `embed/BUILD.gn`, `crate/sdk/plugin/src/host/mod.rs`, `crate/sdk/plugin/src/host/window.rs`, `crate/sdk/plugin/src/host/event.rs`, `crate/sdk/plugin/src/host/ui.rs`, `crate/sdk/plugin/src/host/error.rs`
前置依赖: 1706, 1707, 1802, 1805

## 一、闭环目标

三个核心源文件在 P18 其他卡改完之后仍是巨型单文件（`plugin_context.cc` 2199 行、`plugin_env.cc` 2149 行、`crate/sdk/plugin/src/host.rs` 2032 行），把多条正交职责耦合在一个编译单元里，增量编译慢、接口边界模糊。本卡按单一职责垂直拆分，**纯移动**，不改任何外部契约与行为。

## 二、核心设计与规范要求

1. **`plugin_context.cc`（2199 行）拆成 5 个编译单元**

   > 按 650 行上限实测：`BindBuiltin` 到 `DeliverBuiltinMsg`（974–1381）408 行，`BuiltinCall`（1382–1810）单函数 429 行，加上 `BuiltinWindowHandle`/`BuiltinPlatformCap`/`BuiltinRectValue`（259–550）292 行，审计的“三段 4 文件”会留下一张 700 行与一张 1126 行的表，切不开。

   - `plugin_context.cc`：`ResetKeys`、`Watch`、`OnWeak`、`OnWeakCollected`、`AnyAllowed`、`AnyBuiltin`、`Install`、`Release`、`Close`、`DeliverEvent`、`Prepare`、`Bind`。
   - `plugin_builtin_value.cc`：`BuiltinWindowHandle`、`BuiltinPlatformCap`、`BuiltinRectValue` 与只给内建绑定用的匿名 helper。
   - `plugin_builtin_bridge.cc`：`BindBuiltin`、`StartBuiltinCall`、`SettleBuiltinCall`、`DrainBuiltinCalls`、`WakeBuiltin`、`DrainBuiltinTask`、`ForgetBuiltinEvent`、`DropBuiltinEvent`、`BuiltinEventCall`、`ForgetBuiltinMsg`、`MsgCallback`、`BuiltinMsgDeliver`、`DeliverBuiltinMsg`。
   - `plugin_builtin_call.cc`：`BuiltinCall`（单函数 429 行，独占一个单元）。
   - `plugin_dispatch.cc`：`Throw`、`Refuse`、`ThrowNamed`、`BindCallback`、`CallCallback`、`MethodCallback`、`RunEntry`、`RunChannel`。
   - `plugin_future.cc`：`CallFuture`、`PollFuture`、`SettleFuture`、`RejectFuture`。
   - 被两个以上单元用到的 helper 放进已有的 `plugin_context.h`，不新建“internal.h”大杂烩。
2. **`plugin_env.cc`（2149 行）拆成 5 个子域**

   > 按 650 行上限实测：`ValueCall`（1501–1623）122 行、`ChannelDescOkay` 到 `ChannelDrop`（1624–1697）74 行都要另找位置，否则 `env_host.cc` 会到 697 行。

   - `env_value.cc`：`KeyTable`、`KeyText`、`KeyOf`、`LocalOfWord`、`TypeName`、`IsIntegral`、`WantText`、`RangeText`、`SlotFromValue`、`ValueFromSlot`、`ObjGet`/`ObjSet`/`ArrGet`/`ArrSet`、`ValueCall`。
   - `env_handle.cc`：`OwnNew`/`OwnTake`/`BorrowAt`/`Attach`/`Attached`/`Kept`/`DropKeep`/`WeakGet`/`DropWeak`/`CreateFn`/`StoreValue`、`ClosureCall`。
   - `env_buffer.cc`：`BufferBytes`/`BytesOf`/`DataOf`、`BufAlloc`/`BufCommit`/`BufAbort`/`BufNew`/`BufPin`/`BufUnpin`/`BufLiveRelease`、`SpawnBlocking`。
   - `env_host.cc`：`WindowOp`（1802 收口后的单入口）、`WindowCap`、`CallerGet`、`UiPost`、`CallTake`、`CallCancel`。
   - `env_channel.cc`：`ChannelDescOkay`、`ChannelNew`、`ChannelCall`、`ChannelEmit`、`ChannelDrop`。
   - `plugin_env.cc`：只剩 `PluginHostTable()`（`kHostTable` 的装配与导出；1802 把 18 个窗口入口收成 1 个后约 60 行）。
   - 共享的 `Place`、`ThrowType` 等放 `plugin_env.h`，不重复定义。
3. **`crate/sdk/plugin/src/host.rs`（2032 行）拆成 `host/` 目录**
   - `host/mod.rs`：模块声明与重导出、`Caller`/`CallerKind`/`caller_raw`、`Op` 状态机与 `Call<T>`、`WindowId`/`Window`/`Rect`/`Shape` 的公共入口（`Env::window`/`Env::create_window` 的转发）。
   - `host/window.rs`：`WindowOptions`、`WindowChange`、`SetArgs`、`Op` 的 18 种 `window_op` 封装。
   - `host/event.rs`：`WindowEvent`/`EventKind` 与订阅、退订流（`Env::on_window`、`Subscription`）。
   - `host/ui.rs`：`RunOnUi`、`UiOut`、`run_ui`/`drop_ui`、`Env::run_on_ui`。
   - `host/error.rs`：1802 收口后的 `HostError`/`HostErrorKind` 与 `Display`/`From<HostError> for JsError`。
   - 删除 `host.rs`（否则与 `host/` 目录同名冲突），`lib.rs` 的 `pub mod host;` 与 `pub use host::{…}` 路径保持不变。
4. 拆分产生的重复 helper、只被一个文件用到的 `use`、以及 1802/1805 之后留下的死函数一并删除；`embed/BUILD.gn` 的 `source_set("plugin_host")`（`plugin_env.cc` 一族）与 `source_set("plugin_context")`（`plugin_context.cc` 一族）源文件列表同步。

## 三、测试

- 纯重构零回归：`embed/plugin/plugin_host_test.cc`、`v8_test.cc`、`handle_test.cc`、`lifecycle_test.cc` 全部通过，用例数不变。
- `crate/sdk/plugin` 的 `tests/value.rs`、`tests/fn_li.rs` 通过，用例数不变。
- `gn check` 通过（新文件名进入正确的 target，没有循环 include）。

## 四、相对参考路径

- `./embed/plugin/plugin_context.cc`
- `./embed/plugin/plugin_context.h`
- `./embed/plugin/plugin_env.cc`
- `./embed/plugin/plugin_env.h`
- `./embed/BUILD.gn`
- `./crate/sdk/plugin/src/host.rs`
- `./crate/sdk/plugin/src/lib.rs`

## 五、验收标准与执行命令

- `wc -l embed/plugin/plugin_context.cc embed/plugin/plugin_builtin_value.cc embed/plugin/plugin_builtin_bridge.cc embed/plugin/plugin_builtin_call.cc embed/plugin/plugin_dispatch.cc embed/plugin/plugin_future.cc` 每项 < 650；`wc -l embed/plugin/plugin_env.cc` < 120；`wc -l embed/plugin/env_*.cc` 每项 < 650。
- `wc -l crate/sdk/plugin/src/host/*.rs` 每项 < 650，且 `test ! -e crate/sdk/plugin/src/host.rs`。
- 命令：`bun script/build.js web0:web0_plugin_host_test web0:web0_plugin_v8_test web0:web0_client` 后跑三个测试目标、`cargo test -p web0_plugin -p web0_plugin_test_host`、`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

### 甄别记录（2026-12-13）

- 分类 **A**：纯文件移动 + GN 列表与 Rust `mod` 声明，本机 macOS 增量构建与既有测试可验证。
- 核验成立：`embed/plugin/plugin_context.cc` 2199 行、`embed/plugin/plugin_env.cc` 2149 行、`crate/sdk/plugin/src/host.rs` 2032 行；`plugin_context.cc` 的职责分界确实落在 `BindBuiltin`(`:974`) 起、`Throw`(`:1811`) 起、`CallFuture`(`:2028`) 起三段。
- 核验成立：`plugin_env.cc` 的 `KeyTable`/`KeyOf`(`:67`/`:248`)、句柄族（`OwnNew` `:568` 起）、窗口族（`WindowCreate` `:1078` 起）、缓冲族（`BufAlloc` `:824` 起）、通道族（`ChannelDescOkay` `:1624` 起）五段与卡的五个子域对得上。
- 改写：审计的 `plugin_context.cc` “三段 4 文件”与 `plugin_env.cc` “4 个子域”都过不了 650 行上限——实测 `BindBuiltin`–`DeliverBuiltinMsg` 408 行、`BuiltinCall` 单函数 429 行、`BuiltinWindowHandle` 一族 292 行，`ValueCall` 122 行 + 通道族 74 行会把 `env_host.cc` 顶到 697 行。本卡按实测切成 `plugin_context.cc` + `plugin_builtin_value.cc`/`plugin_builtin_bridge.cc`/`plugin_builtin_call.cc`/`plugin_dispatch.cc`/`plugin_future.cc`（5 个新文件），以及 `plugin_env.cc` + `env_value`/`env_handle`/`env_buffer`/`env_host`/`env_channel`（5 个新文件），每片 < 650。
- 改写：审计给的行号区间（`plugin_context.cc` 的 `L965–1820`/`L1822–2038`/`L2039–2210`、`plugin_env.cc` 的 `2149` 行）已随 P17 漂移，本卡全部改成符号清单，拆完以 `wc -l` 验收。
- 改写：审计说“`plugin_env.cc` 只保留 `kHostTable` 与 `HostTable()`（<120 行）”——实测 `PluginHostTable()` 现在是 79 行（1802 之后约 60 行），<120 行成立，本卡按 120 验收。
- 改写：审计说“拆分同时清理拆分暴露的死代码”——纯移动卡里顺手删函数会让 review 无法用 `git diff -M` 判定“只是移动”；死代码清理放本卡最后一步单列，且必须是 1802/1805 之后已无调用者的符号。
- 依赖调整：原卡前置只有 `1706,1707,1802,1805`，本卡实际还必须在 `1803`/`1804`（`host.rs`、`entry.rs`）与 `1807`（`lib.rs` 的 feature 门）之后，否则拆完还要再拆一次；依赖表保留最小集，顺序写在下面的重叠说明里。
- 文件重叠（先后）：本卡是 P18 里最后一张改这些文件的卡——`1802`（`plugin_env.cc`/`plugin_context.cc`/`host.rs`）、`1803`（`host.rs`）、`1804`（`entry.rs` 与 `fast_call.cc`，不同文件）、`1805`（`plugin_env.cc`/`plugin_context.h`）全部先完成。本卡之后才轮到 `2002`（`plugin_context.cc` 的 msg 通道）、`1903`（`host_service.cc`）、`1904`（`plugin_host.cc`）、`2003`（`export.rs` 与 `plugin_env.cc` 的 cap 字段）、`2402`（`buffer.cc`/`handle.h`）。`1807` 的 `host` feature 门若先于本卡落地，只需把 `lib.rs` 的 `pub mod host;` 加 `#[cfg(feature = "host")]`，与本卡不冲突。
