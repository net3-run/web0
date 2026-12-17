# 2509 ABI 收口：ui_post 去 caller 往返，删 buf_live_alive

目标包: web0_plugin_sys, web0_plugin, embed
目标文件: ./crate/sdk/plugin_sys/src/lib.rs, ./crate/sdk/plugin/src/host/ui.rs, ./crate/sdk/plugin/src/host/mod.rs, ./crate/sdk/plugin_test_host/src/lib.rs, ./embed/include/web0_plugin.h, ./embed/plugin/plugin_env.cc, ./embed/plugin/host_service.cc, ./embed/plugin/buffer.cc, ./crate/sdk/plugin_sys/tests/layout.rs
前置依赖: 1802, 2303

## 一、闭环目标

`run_on_ui` 每次投递，SDK 先调一次 `caller_get` 问宿主「我是谁」，为 origin 做一次堆分配，再把它原样递回给宿主。宿主自己就能从 env 读到调用者身份，1802 对 `window_op` 已经这么做了；这条往返还留着插件伪造 caller 的口子。另一头，`buf_live_alive` 在 2303 之后生产代码零调用，却仍在 `host_check` 的必填清单里，每个宿主都得多实现一个永不被调的函数指针。

## 二、核心设计与规范要求

1. `UiPost` 删掉 caller 参数；`RunOnUi::poll` 删掉取 caller 的往返，`Caller::to_sys` 没有其他使用者就一并删。
2. `web0_pl_host_t`、Rust 的 `Host`、`host_check` 的必填清单与 `BufLiveAliveFn` 类型里一并删掉 `buf_live_alive`；`plugin_test_host` 的 `live_alive_calls` 探针随之退役。
3. `ABI_VERSION` 升一位，不留向下兼容分支。
4. 动手前先读 `embed/plugin/plugin_env.cc`、`host_service.cc`、`buffer.cc`，确认 `ui_post` 的宿主实现确实不读 caller，找到 `buf_live_alive` 的宿主实现与填表位置。

## 三、测试

- `plugin_test_host` 的 `ui_post` 假宿主删掉 caller 形参；`caller_gets` 的断言扩展为 `run_on_ui` 路径零次 `caller_get`（`plugin` 的 `work_of_the_ui_thread_comes_back`，`plugin_tray` 的 `create_makes_a_tray_on_one_round_of_the_ui_thread`）。
- `a_pin_keeps_the_bytes_past_the_call` 对 `live_alive_calls` 探针的断言随之退役：寿命标记只有原地读一条路，不再有可计数的宿主调用。
- `cargo test -p web0_plugin -p web0_plugin_test_host -p web0_plugin_tray`（托盘的 `create`、`rm`、`iconSet` 全走这条路径）；`web0_plugin_host_test` 的 UI 任务用例；`layout.rs` 与 `tests/c/probe.c` 对表更新。

## 四、相对参考路径

- ./crate/sdk/plugin/src/host/ui.rs:130
- ./crate/sdk/plugin/src/host/mod.rs:181
- ./crate/sdk/plugin/src/host/mod.rs:550
- ./crate/sdk/plugin_sys/src/lib.rs:560
- ./crate/sdk/plugin_sys/src/lib.rs:841
- ./crate/sdk/plugin_sys/src/lib.rs:886
- ./crate/sdk/plugin_sys/src/lib.rs:978
- ./embed/include/web0_plugin.h

## 五、验收标准与执行命令

- `grep -rn "buf_live_alive" crate/ embed/include embed/plugin` 无输出。
- `RUSTC_WRAPPER= ./test.sh`、`RUSTC_WRAPPER= ./sh/clippy.sh`、`cargo +nightly fmt --check` 全绿。
- `cargo test -p web0_plugin -p web0_plugin_test_host -p web0_plugin_tray` 全过。
- C++：`bun script/build.js web0:web0 web0:web0_client_test web0:web0_host_test web0:web0_plugin_host_test web0:web0_plugin_v8_test`，四个测试二进制在 `engine/out/<构建键>/` 下直接跑全过；`web0.app` 冒烟 `--test /tmp/web0_smoke.js` 退出 0。
- 引擎宿主重验（ABI 变了）：`bun script/build.js web0:web0_engine web0:web0_engine_static web0:web0_engine_host_dylib web0:web0_engine_host_static`，`embed/test/host_dylib.sh` 与 `embed/test/host_static.sh` 退出码 0。
- `bun tool/issuePlanCheck.js`、`bun tool/issueRefCheck.js`、`bun tool/featureMatrixCheck.js` 0 错误；`gn check //web0:web0_client` OK。

### 实现记录（2026-12-17）

#### 动手前读到的事实

- `ui_post` 的宿主实现（`embed/plugin/env_host.cc` 的 `UiPost`）对 caller 只做 `Exact` 的 ABI 形状校验，从不读 `kind`/`window_id`/`token`/`origin` 任何身份字段；它转发给 `HostService::PostUiTask`（`embed/plugin/host_service.cc`）的参数只有 `context`、`task`、`call`、`out_token`，服务侧签名本就没有 caller。宿主内若需要调用方身份，从登记记录 `ContextRecord` 取（`BeginLocked` 填 `HostCaller`，1802 的 `window_op` 与事件投递用的正是这一来源）。
- `buf_live_alive` 的宿主实现是 `embed/plugin/env_buffer.cc` 的 `BufLiveAlive`（读 life block 的 `alive` 原子量），声明在 `embed/plugin/plugin_env.h`，填表在 `embed/plugin/plugin_env.cc` 的 `PluginHostTable` designated initializer。2303 之后 SDK 读的是块内标记（`Live::is_alive` 原地读），宿主表这一项生产代码零调用。

#### 改动

- `UiPost` 删 caller 形参（`web0_plugin.h`、`plugin_env.h`、`env_host.cc`、Rust `UiPost` 类型、`plugin_test_host` 假宿主、`layout.rs`）；`RunOnUi::poll` 删掉 `caller_raw` → `Caller::to_sys` 的往返。
- `Caller::to_sys` 删除；它唯一的支撑 `CallerKind::abi`/`ABI_LI` 一并退役。`Env::caller()`（`caller_raw`）保留，仍是插件读自己身份的公开入口。
- `buf_live_alive` 全链删除：`web0_pl_buf_live_alive_fn_t`、宿主表字段、`BufLiveAliveFn`、`host_check` 必填项、`BufLiveAlive`、`plugin_test_host` 的假实现与 `live_alive_calls` 探针、`layout.rs`、`tests/c/probe.c`。头文件与 `plugin_sys` 文档改为「寿命块是两个原子量，原地读标记」的口径。
- `WEB0_PL_ABI_VERSION` 与 `ABI_VERSION` 升为 `0x0001000C`，两侧版本注释同步（1401 后再次升位：`HostFns` 归一化表、`plugin_derive`、`web0_engine.h` 不受字段删除影响，`ui_post`/`caller_get` 仍在表中）。
- `caller_gets` 断言扩展：`plugin` 与 `plugin_tray` 的 `run_on_ui` 用例断言零次 `caller_get`。断言放在整条路径走完之后（`run_ui_tasks` 与取结果的二次 poll 之后），字面覆盖投递与取结果两段，不靠读代码背书；托盘侧 `serial()` 补 `caller_gets = 0`（与 `reset_window` 对齐），断言不因同进程先前的用例顺序敏感。两处断言用临时探针验证过：把 `caller_raw` 调用临时加回 poll，两条用例在断言处挂（`left: 1, right: 0`），撤掉后恢复全绿。
