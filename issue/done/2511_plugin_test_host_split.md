# 2511 plugin_test_host 按职责拆分

目标包: web0_plugin_test_host
目标文件: ./crate/sdk/plugin_test_host/src/lib.rs, ./crate/sdk/plugin_test_host/src/state.rs, ./crate/sdk/plugin_test_host/src/value.rs, ./crate/sdk/plugin_test_host/src/handle.rs, ./crate/sdk/plugin_test_host/src/buffer.rs, ./crate/sdk/plugin_test_host/src/future.rs, ./crate/sdk/plugin_test_host/src/window.rs, ./crate/sdk/plugin_test_host/src/channel.rs
前置依赖: 1806

## 一、闭环目标

`plugin_test_host` 是被 `web0_plugin`、`web0_plugin_tray`、`web0_app_sysinfo` 等测试 crate 链接的公共假宿主，单文件 2704 行，揉了七类正交职责，全部 `pub` 平铺在一个命名空间里。1806 只拆了生产码，测试夹具没动。

## 二、核心设计与规范要求

1. 按「状态与探针计数」「值表与 obj、arr 族」「句柄与资源族」「buffer 与 pin 族」「future 与 waker 族」「窗口、ui_post 与 call_take 族」「channel 与方法族」拆成七个模块文件，`lib.rs` 只留测试入口与模块声明。
2. 不做二次导出：下游测试 crate 直接从具体模块 `use`，各处导入随之改到模块路径。
3. 纪律照 1806：先纯移动，保证 `git diff -M` 可审；清理单列最后一步。

## 三、测试

- 五个下游测试 crate 的用例数与结果不变；`cargo test -p web0_plugin_test_host` 通过。

## 四、相对参考路径

- ./crate/sdk/plugin_test_host/src/lib.rs
- ./issue/done/1806_monolith_split_plugin_and_host.md

## 五、验收标准与执行命令

- 单文件均低于 650 行，与 1806 同一口径。
- `./test.sh`、`./sh/clippy.sh` 全过。

### 实现记录（2026-12-17）

#### 拆分结果（wc -l，全部 < 650）

| 文件 | 行数 | 职责 |
| --- | --- | --- |
| `src/lib.rs` | 133 | 测试入口与模块声明：`pub mod` 七行、`install()`（ABI 表装配）、`env()`、`fast_isolate()`/`fast_env_of()`（fast call 的 isolate/env 命名，`fast_env_of` 是表内入口） |
| `src/state.rs` | 393 | 状态与探针计数：`State` 全部字段、全部记录类型（`Value`/`Thrown`/`HostBuf`/`Allocation`/`FakeLive`/`Settled`/`Promise`/`FakeFuture`/`Held`/`Kept`/`TypeEntry`/`Closure`/`MethodEntry`/`FakeChannel`/`FakeChannelCall`/`FakeCall`/`CallState`/`FakeUi`/`FakeSub`/`FakeResult`）、`state`/`lock_state`/`serial`、`buf_bytes` |
| `src/value.rs` | 564 | 值表与 obj、arr 族：`value_of`/`push`/`key_intern`/`key_of`、obj/arr 六入口、`throw_error`/`throw_in_call`/`fill_thrown_message`（thrown 记录的写入端）、`value_call` 与 override、slot 构造族与 `to_slot`/`from_slot`/`slot_value` |
| `src/handle.rs` | 396 | 句柄与资源族：`add_obj`（资源类型注册）、`handle_of`/`slot_of`/`obj_key`/`held_of`、own/borrow/attach、keep/kept/drop 与 weak 族、`create_fn`、`finalize_res`/`finalize_closure`/`res_at` |
| `src/buffer.rs` | 404 | buffer 与 pin 族：`alloc_token`/`alloc_of`、buf_alloc/commit/abort/new/pin/unpin、`buf_live`/`buf_live_release`/`buf_live_alive`、上下文生命（`keep_alive_add`/`keep_alive_release`/`context_alive`/`keep_alive_count`/`keep_alive_any`/`close_context`/`reopen_context`）、`buffer_of`/`buf_word`/`buf_slot`/`buf_text`/`pinned_count` |
| `src/future.rs` | 55 | future 与 waker 族：`wake_waker`、`spawn_blocking`（表内没有 future 专列入口，future 的记录字段由测试直接读 `State`） |
| `src/window.rs` | 588 | 窗口、ui_post 与 call_take 族：`empty_result`/`result_slot`/`fake_caller`/`waker_of`/`start_op`、`caller_get`/`window_cap`/`window_op`（含 subscribe/unsubscribe）、`ui_post`、`call_take`/`call_cancel`、`complete_call`/`complete_call_result`/`run_ui_tasks`、`drop_subscription`/`deliver_event(_kind)`、`pending_token(s)`/`take_ops`/`reset_window` |
| `src/channel.rs` | 262 | channel 与方法族：`channel_of`/`channel_new`/`post_channel`/`channel_call`/`channel_emit`/`channel_drop`/`channel_call_count`/`run_channel_calls`/`desc_drops`/`close_channels`、`add_fn`/`add_method`（两个 `FnDesc` 注册入口） |

边界归属的三个判断：记录类型全部随 `State` 进 `state.rs`（`State` 聚合了它们，类型分散会造出 state↔各族六对互相引用）；keep-alive 与 close/reopen context 进 `buffer.rs`（守卫的是 `FakeLive` 生命块，`close_context` 同时清 keep-alive 与 pin）；`throw_error`/`throw_in_call`/`fill_thrown_message` 与 `value_call` 同进 `value.rs`（都是调用抛错的读写端）。

#### 模块间依赖方向（无互相引用）

`value → state`、`handle → state, value`、`buffer → state, value`、`future → state`、`window → state, crate::env`、`channel → state, value, crate::env`、`lib.rs → 全部`。`env()`/`install()` 留在根，三个模块（`value`、`window`、`channel`）`use crate::env`。唯一可能成环的点：`to_slot` 的 `TAG_BUF` 分支读 `buf_bytes`，若 `buf_bytes` 留在 buffer.rs 就是 value↔buffer 互相引用——把它随 `HostBuf` 放进 `state.rs`，环消除。

#### 下游导入与用例数（改前 → 改后，全部不变）

| crate / 测试目标 | 用例数 | 导入改动 |
| --- | --- | --- |
| `web0_plugin`（`tests/value.rs`） | 121 → 121，全过 | glob `use web0_plugin_test_host::*` 改为按模块显式导入（1 行 → 23 行） |
| `web0_plugin`（`tests/fn_li.rs`） | 1 → 1，全过 | 1 行：`lock_state` → `state::lock_state` |
| `web0_plugin`（lib 单测） | 5 → 5，全过 | 无（不依赖 test_host） |
| `web0_plugin_tray`（`tests/tray.rs`） | 22 → 22，全过（lib 单测 1 → 1） | 导入块按模块分组（4 行 → 9 行）；`web0_plugin_test_host::serial()` 限定路径随 fixrs 改写为 `state::serial()` 并入 use |
| `web0_app_sysinfo`（`tests/bind.rs`） | 13 → 13，全过（sampler 11 → 11，不依赖 test_host） | 导入块按模块分组（3 行 → 6 行） |
| `template/plugin`（`tests/host.rs`，经 `bun script/pluginNew.js` 实例化后跑） | 1 → 1，全过 | 1 行：`none_slot`/`u32_slot` → `value::{none_slot, u32_slot}` |
| `web0_plugin_test_host` 自身 | `cargo test -p`：0 tests，ok | — |

改动前基线也按同样口径数过：174（工作区三 crate）+ 1（模板实例）。

#### 纯移动与清理两步的 diff

- 纯移动：`lib.rs` 2704 → 133 行（`git diff` 对 lib.rs 为 +31/−2602，31 行全是模块声明与导入）；七个新文件逐块用原行号区间切出，脚本核验 27 个搬运区间与 `HEAD:lib.rs` 逐字节一致，唯三例外：`buf_bytes` 由 `pub` 收窄为 `pub(crate)`（随 `HostBuf` 迁入 `state.rs`，crate 外本无使用者），`to_slot` 由私有放宽为 `pub(crate)`（`buffer.rs` 的 `buf_slot` 跨模块调用它，这是拆分真正要求的可见性），与清理步删除的 `load_state_mut` 区间。
- 清理（单列，仅两处）：删除 `load_state_mut`——它只是 `lock_state` 的重言包装（1806「拆分产生的重复 helper 一并删除」），唯二调用者在 `value.rs` 的 `set_value_call_override`/`clear_value_call_override`，就地改用 `lock_state`；`value.rs` 头部导入同步去掉它。此外没有别的可见性改动。原 `lib.rs:11` 的 `#[allow(unused_imports)]` 随拆分消失，新文件里没有任何 `allow`。
- `./sh/clippy.sh` 内的 fixrs/fmt 把 tray.rs 的限定路径归并进 use（上表已注），与手写内容等价。

#### 门禁输出

- `RUSTC_WRAPPER= cargo nextest run -p web0_plugin_test_host`：编译通过，0 tests（crate 无测试；`cargo test -p` 同样 ok）。
- `RUSTC_WRAPPER= ./test.sh`：exit 0，bun tests + nextest 337 tests 全过。日志里仅有的警告是 `unexpected_cfgs: static-plugin`，来自 1401 正在改的 `plugin_derive`，非本卡。
- `RUSTC_WRAPPER= ./sh/clippy.sh`：exit 0（`-D warnings` 下全 workspace --tests --all-features 通过）。
- `cargo +nightly fmt --check`：exit 0。
- `bun tool/issuePlanCheck.js && bun tool/issueRefCheck.js && bun tool/featureMatrixCheck.js`：errors 0 / bad 0 / errors 0。
- 并行注意：1401（embed/、template、plugin_derive）与 2514（tool/icon）的进行中改动在同一工作区，本卡未触碰；`tests/value.rs` 编译时出现的 `static-plugin` cfg 警告属 1401。
