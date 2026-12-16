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

- `plugin_test_host` 的 `ui_post` 假宿主删掉 caller 形参；`caller_gets` 的断言扩展为 `run_on_ui` 路径零次 `caller_get`。
- `cargo test -p web0_plugin -p web0_plugin_test_host -p web0_plugin_tray`（托盘的 `create`、`rm`、`iconSet` 全走这条路径）；`web0_plugin_host_test` 的 UI 任务用例；`layout.rs` 对表更新。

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
- `./test.sh`、`./sh/clippy.sh`、C++ 测试目标全绿。
