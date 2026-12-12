# 1806 拆分巨型单文件 plugin_context.cc、plugin_env.cc 与 sdk/plugin/host.rs

目标包: `embed/plugin`, `embed/BUILD.gn`, `crate/sdk/plugin`
目标文件: `embed/plugin/plugin_context.cc`, `embed/plugin/plugin_builtin_bridge.cc`, `embed/plugin/plugin_dispatch.cc`, `embed/plugin/plugin_future.cc`, `embed/plugin/plugin_env.cc`, `embed/plugin/env_value.cc`, `embed/plugin/env_handle.cc`, `embed/plugin/env_host.cc`, `embed/BUILD.gn`, `crate/sdk/plugin/src/host/mod.rs`, `crate/sdk/plugin/src/host/window.rs`, `crate/sdk/plugin/src/host/event.rs`, `crate/sdk/plugin/src/host/ui.rs`, `crate/sdk/plugin/src/host/error.rs`
前置依赖: 1706, 1707, 1802, 1805

## 一、闭环目标

当前三个核心源文件已膨胀为 2000+ 行的巨型单文件（`plugin_context.cc` 2210 行、`plugin_env.cc` 2149 行、`crate/sdk/plugin/src/host.rs` 2032 行），把多条正交职责耦合在同一编译单元内，导致编译增量慢、接口边界模糊、审查与维护成本极高。本卡按单一职责垂直拆分，不改变任何外部契约，同时清理拆分暴露的死代码与冗余辅助函数。

## 二、核心设计与规范要求

1. **拆分 `embed/plugin/plugin_context.cc`（2210 行）为 4 个职责清晰的文件**
   - `plugin_context.cc`：仅保留 V8 上下文生命周期管理（`Install`/`Watch`/`OnWeak`/`Release`/`Close`/`Prepare`/`Bind`/`AnyAllowed`/`AnyBuiltin`/`BuiltinGrant`）。
   - `plugin_builtin_bridge.cc`：承接 `BindBuiltin`/`StartBuiltinCall`/`SettleBuiltinCall`/`DrainBuiltinCalls`/`WakeBuiltin`/`BuiltinEvent*`/`BuiltinMsg*`/`BuiltinCall`（原 L965–1820）。
   - `plugin_dispatch.cc`：承接 `Throw`/`Refuse`/`BindCallback`/`CallCallback`/`MethodCallback`/`RunEntry`/`RunChannel`（原 L1822–2038）。
   - `plugin_future.cc`：承接 `CallFuture`/`PollOnce`/`PollFuture`/`SettleFuture`/`RejectFuture`（原 L2039–2210）。
2. **拆分 `embed/plugin/plugin_env.cc`（2149 行）为 4 个子域文件**
   - `env_value.cc`：`KeyTable`、`KeyOf`、对象/数组读写、以及 `SlotFromValue`/`ValueFromSlot` 编解码。
   - `env_handle.cc`：`Resource` 包装与借用、`Private` 槽、`Keep`/`Weak` 全局句柄、闭包与跨线程通道。
   - `env_host.cc`：`window_op`（1802 收口后）、`UiPost`、`Blocking`、`CallerGet`、`CallTake`/`CallCancel`。
   - `plugin_env.cc`：仅保留 `kHostTable` 汇总装配与 `HostTable()` 导出（<120 行）。
   - 同步更新 `embed/BUILD.gn` 的 `plugin_context` / `plugin_host` 源文件列表。
3. **拆分 `crate/sdk/plugin/src/host.rs`（2032 行）为 `host/` 目录模块**
   - `host/mod.rs`：模块导出、调用者身份（`Caller`/`CallerKind`）与共享 `Op` 状态机。
   - `host/window.rs`：窗口句柄、打开选项（`WindowOptions`）与单一 `window_op` 封装。
   - `host/event.rs`：窗口事件订阅/退订流。
   - `host/ui.rs`：`run_on_ui` 跨线程 UI 派发与等待。
   - `host/error.rs`：1802 收口后的紧凑 `HostError` 与 `HostErrorKind`。
   - 每个子文件控制在 400 行以内，删除拆分后不再需要的重复内部 helper 与死代码。

## 三、测试

- 全量编译并运行 `embed/plugin` 与 `crate/sdk/plugin` 全部单测与集成测试，确认纯重构零行为回归。

## 四、相对参考路径

- `embed/plugin/plugin_context.cc`
- `embed/plugin/plugin_context.h`
- `embed/plugin/plugin_env.cc`
- `embed/BUILD.gn`
- `crate/sdk/plugin/src/host.rs`

## 五、验收标准与执行命令

- `plugin_context.cc`、`plugin_env.cc` 与 `host/` 下任意单文件均低于 650 行，职责单一清晰。
- 增量编译时间可观测下降，零未引用死函数或多余头文件包含。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。
