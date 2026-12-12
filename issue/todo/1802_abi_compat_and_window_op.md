# 1802 清理 C ABI 向下兼容脚手架，18 个窗口入口收口为单一 window_op

目标包: `embed/include`, `embed/plugin`, `crate/sdk/plugin_sys`, `crate/sdk/plugin`
目标文件: `embed/include/web0_plugin.h`, `embed/plugin/plugin_env.cc`, `embed/plugin/host_service.cc`, `embed/plugin/plugin_host.cc`, `embed/plugin/plugin_context.cc`, `crate/sdk/plugin_sys/src/lib.rs`, `crate/sdk/plugin/src/host.rs`, `crate/sdk/plugin/src/entry.rs`
前置依赖: 1702, 1704, 1708

## 一、闭环目标

本项目不需要任何 ABI 向下兼容，当前 C ABI 与 Rust SDK 中充斥着大量按历史小版本演进残留的 `struct_size` / `WEB0_PL_FIELD_END` 探测、18 个重复窗口函数指针、以及每次窗口调用往返拷贝 `caller` 的性能浪费。本卡一次收口：

1. 彻底删除所有历史版本 `struct_size` / `WEB0_PL_FIELD_END` 分支与 24 个 `END_*` 探测常量，握手期只做一次严格的 `abi_version == WEB0_PL_ABI_VERSION` 相等校验。
2. 将 `web0_pl_host_t` 中 18 个窗口操作函数指针及双端 18 套包装函数，直接收口为单一 `window_op(env, const web0_pl_window_op_t*, const web0_pl_call_t*, uint64_t*)`。
3. 消除 `Op::start` 每次窗口操作先调 `caller_raw` 拷贝 `origin` 到 TLS 再堆分配 `String` 回传 C++ 的冗余往返（C++ 已有 `env` 对应的上下文身份）。
4. 将 `HostError` 8 个重复变体收口为紧凑结构体 `HostError { kind, code, message: Cow<'static, str> }`，静态错误零堆分配。

## 二、核心设计与规范要求

1. **删除所有向下兼容与防御式结构大小探测**
   - 握手入口（`web0_plugin_main`、`plugin_host.cc`、`entry.rs:336-380`）仅保留一次 `abi_version == WEB0_PL_ABI_VERSION` 与 `struct_size == sizeof(...)` 精确相等断言；不匹配直接返回 `ERR_ABI`，禁止部分字段填充（删掉 `entry.rs:355-378` 的 `need_name`/`need_register`/`need_created`/`need_destroyed` 分支与 `entry.rs:312` 的 `callback_check`）。
   - 删除 `embed/plugin/plugin_env.cc` 中所有热路径 `WEB0_PL_FIELD_END` 分支（`WindowOptions` L1089–1152、`CallTake` L1463–1486、`ClosureDesc` L785、`BlockingDesc` L976、`ChannelDesc` L1628）。
   - 删除 `embed/plugin/host_service.cc:67-80,482` 的 `CallerStructOkay`/`CallStructOkay`/`ResultStructOkay` 部分长度兼容判断、`embed/plugin/plugin_host.cc:97-152` 的 `FnDesc` 旧版字段探测、`embed/plugin/plugin_context.cc:2048` 的 `Future` 长度探测。
   - 删除 `crate/sdk/plugin/src/host.rs:93-155` 的全部 24 个 `const END_*`、`window_entry()` 版本检查函数，以及 `CallerKind::Unknown` 兼容变体。
2. **18 个窗口 C ABI 入口合并为单一 `window_op`**
   - `embed/include/web0_plugin.h:762-974`：删除 `window_create`、`window_close`、`window_show`、`window_hide`、`window_bounds_get`、`window_bounds_set`、`window_move`、`window_drag`、`window_ignore_mouse`、`window_shape_set`、`window_on`、`window_off`、`window_title_get`、`window_title_set`、`window_focus`、`window_minimize`、`window_maximize`、`window_set` 等 18 个函数指针，统一为一个 `window_op` 入口 + tagged union `web0_pl_window_op_t`（对齐 1702 已统一的 C++ `WindowOp` DTO）。
   - 同步删除 `embed/plugin/plugin_env.cc:1076-1391` 与 `crate/sdk/plugin/src/host.rs:647-805` 的 18 套重复样板包装，缩减 `web0_pl_host_t` 体积与维护面。
3. **消除 `Op::start` 的冗余 `caller_get` 往返与字符串分配**
   - 当前 `host.rs:638` 每次发窗口操作都先调 `caller_raw(env)` → C++ `CallerGet`（`plugin_env.cc:1035`）拷贝 `origin` 到 `thread_local std::string` → Rust 分配 `String`（`host.rs:192`）→ 构造 `sys::Caller` 传回 C++ `StartWindowOp`（而 C++ 仅读取 `caller->window_id`）。
   - 改为 `window_op` 直接接收 `env`，C++ 从 `PluginContext` 直接读取 `HostCaller`（零拷贝、零字符串分配、少一次跨 ABI 调用）。`caller_get` 仅保留给插件显式查询调用者信息的公开 API。
4. **`HostError` 紧凑化**
   - `crate/sdk/plugin/src/host.rs:469-540`：将 8 个各自携带 `{ message: String, code: i32 }` 的枚举变体替换为 `pub struct HostError { pub kind: HostErrorKind, pub code: i32, pub message: Cow<'static, str> }`；所有静态回退错误（如 `NOT_ALLOWED_TEXT`）直接用 `Cow::Borrowed`，零堆分配。

## 三、测试

- 更新 `crate/sdk/plugin_sys/tests/layout.rs` 与 `embed/plugin/plugin_host_test.cc`，验证新的 `web0_pl_host_t` 布局与单一 `window_op` 全部 18 种窗口操作的正常/错误路径。
- 验证 `abi_version` 不匹配直接拒绝，无历史版本部分兼容路径。
- 基准/单测确认 `Op::start` 不再触发 `caller_get` 与额外字符串分配。

## 四、相对参考路径

- `embed/include/web0_plugin.h`
- `embed/plugin/plugin_env.cc`
- `embed/plugin/host_service.cc`
- `embed/plugin/plugin_host.cc`
- `embed/plugin/plugin_context.cc`
- `crate/sdk/plugin_sys/src/lib.rs`
- `crate/sdk/plugin/src/host.rs`
- `crate/sdk/plugin/src/entry.rs`

## 五、验收标准与执行命令

- 代码库中零 `WEB0_PL_FIELD_END` 兼容分支、零 `END_*` 常量、零 `window_entry` 版本探测。
- `web0_pl_host_t` 窗口入口由 18 个缩减为 1 个 `window_op`，预计净删 700+ 行胶水代码。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。
