# 1802 清理 C ABI 向下兼容脚手架，18 个窗口入口收口为单一 window_op

目标包: `embed/include`, `embed/plugin`, `crate/sdk/plugin_sys`, `crate/sdk/plugin`
目标文件: `embed/include/web0_plugin.h`, `embed/plugin/plugin_env.cc`, `embed/plugin/host_service.cc`, `embed/plugin/plugin_host.cc`, `embed/plugin/plugin_context.cc`, `embed/plugin/example/plugin.c`, `embed/plugin/plugin_host_test.cc`, `crate/sdk/plugin_sys/src/lib.rs`, `crate/sdk/plugin_sys/tests/layout.rs`, `crate/sdk/plugin_sys/tests/c/probe.c`, `crate/sdk/plugin_sys/tests/c/plugin.c`, `crate/sdk/plugin/src/host.rs`, `crate/sdk/plugin/src/entry.rs`
前置依赖: 1702, 1704, 1708

## 一、闭环目标

本项目不需要任何 ABI 向下兼容。当前 C ABI 与 Rust SDK 中仍有按历史小版本演进残留的 `struct_size`/`WEB0_PL_FIELD_END` 探测、18 个重复窗口函数指针，以及每次窗口调用往返拷贝 `caller` 的浪费。本卡一次收口：

1. 删除所有 `struct_size`/`WEB0_PL_FIELD_END` 局部字段探测与 `END_*` 常量，握手只做 `abi_version == WEB0_PL_ABI_VERSION` 且 `struct_size == sizeof(...)` 的精确相等校验。
2. `web0_pl_host_t` 的 18 个窗口操作函数指针收口为单一 `window_op(env, const web0_pl_window_op_t*, const web0_pl_call_t*, uint64_t*)`。
3. 消除 `Op::start` 每次窗口操作先 `caller_get` 把 `origin` 拷到 TLS 再堆分配 `String` 回传 C++ 的往返。
4. `HostError` 8 个各带 `{ message, code }` 的变体收口为紧凑结构体。

## 二、核心设计与规范要求

1. **删除所有向下兼容与结构大小探测**
   - `embed/include/web0_plugin.h`：删 `WEB0_PL_FIELD_END` 宏与 `WEB0_PL_ABI_MAJOR`/`WEB0_PL_ABI_MINOR`（改用精确相等后无调用者），删每个结构体上方“a table that ends before … answers `WEB0_PL_ERR_ABI`”的段落注释；`abi_version`/`struct_size` 字段保留，语义改为“两侧都必须等于本版本的 `sizeof`”。
   - `entry::main`（导出名 `web0_plugin_main`）与 `PluginHost::Load`（`plugin_host.cc` 里取符号与调 `web0_plugin_main` 的那段）：删 `entry.rs` 的 `field_end`/`need_name`/`need_register`/`need_created`/`need_destroyed` 分支与 `callback_check`，只留 `size == size_of::<sys::Plugin>()` 与 `abi_version == ABI_VERSION` 两个断言。
   - `embed/plugin/host_service.cc`：删 `StructOkay`、`CallerStructOkay`、`CallStructOkay`、`ResultStructOkay` 四个函数，改成一个 `template <typename T> bool Exact(const T& v)` 风格的内联判断（`v.struct_size == sizeof(T)`），调用点保持原语义（不匹配 → `WEB0_PL_ERR_ABI`）。
   - `embed/plugin/plugin_env.cc`：删 `WindowOptions`、`CallTake`/`ResultOf`、`ClosureDesc`、`BlockingDesc`、`ChannelDesc` 上的全部 `WEB0_PL_FIELD_END` 分支。
   - `embed/plugin/plugin_host.cc`：删 `FnDesc` 旧版字段探测（`desc->struct_size < WEB0_PL_FIELD_END(web0_pl_fn_desc_t, entry)` 与 `>= … arg_name_li` 两个分支），改为 `Exact`。
   - `embed/plugin/plugin_context.cc`：删 `CallFuture` 里 `future->struct_size < WEB0_PL_FIELD_END(web0_pl_future_t, drop)`。
   - `crate/sdk/plugin/src/host.rs`：删 24 个 `const END_*`、`window_entry()`、`CallerKind::Unknown`（`CallerKind::of` 改为返回 `CallerKind` 而非 `Option`）。
   - `embed/plugin/example/plugin.c`、`crate/sdk/plugin_sys/tests/c/plugin.c`、`crate/sdk/plugin_sys/tests/c/probe.c` 是这些兼容路径的夹具：`short_desc`（部分 `FnDesc`）、`host->struct_size >= WEB0_PL_FIELD_END(…, add_method)` 分组探测、`WEB0_PL_ABI_MAJOR` 校验都要删，`probe.c` 改为打印 `sizeof`/`offsetof` 供 `layout.rs` 对表。
   - `embed/plugin/plugin_host_test.cc` 有两类用到宏的用例：`struct_size = WEB0_PL_FIELD_END(T, f) - 1` 的**截断拒绝**用例改成 `sizeof(T) - 1`；`struct_size = WEB0_PL_FIELD_END(fn_desc, fast_entry)` 的**旧描述符仍注册**用例整条删除（`:176`、`:247`）。
2. **18 个窗口入口合并为单一 `window_op`**
   - `web0_plugin.h` 删 `web0_pl_window_create_t` … `web0_pl_window_set_t` 18 个 typedef 与 `web0_pl_host_t` 里的 18 个字段，新增 `web0_pl_window_op_t`（tagged union，tag 与字段对齐 P17 的 `embed/plugin/window_op.h`：`WEB0_WIN_CREATE/CLOSE/SHOW/HIDE/BOUNDS_GET/BOUNDS_SET/MOVE/DRAG/IGNORE_MOUSE/SHAPE_SET/ON/OFF/TITLE_GET/TITLE_SET/FOCUS/MINIMIZE/MAXIMIZE/RESTORE/SET`）与函数指针 `window_op`。
   - `embed/plugin/plugin_env.cc` 的 `WindowCreate` … `WindowSet` 18 个 `web0_pl_status_t` 包装合并为一个 `WindowOp(env, const web0_pl_window_op_t*, const web0_pl_call_t*, uint64_t*)`，内部按 tag `switch` 到 `StartWindowOp`；`plugin_host.cc` 填表处与 `plugin_context.cc` 的派发同步改。
   - `crate/sdk/plugin_sys/src/lib.rs` 的 `struct Host` 同样 18 → 1，`WindowOp` 的 Rust 侧镜像用 `#[repr(C)]` union + tag；`crate/sdk/plugin/src/host.rs` 的 `Op::start` 的 18 个 `window_entry(...)` 分支收成一个 `window_op(tag, …)` 调用。
3. **消除 `Op::start` 的 `caller_get` 往返**
   - `window_op` 只接 `env`，C++ 从 `PluginContext` 直接读 `HostCaller`（`StartWindowOp` 当前唯一读取的字段是 `caller->window_id`，其余字段无人读）；`caller_get` 保留为插件显式查询调用者身份的公开入口，窗口路径不再调用。
   - `crate/sdk/plugin/src/host.rs` 的 `caller_raw` 仍留给 `Env::caller`/`Env::capabilities`；窗口派发路径不再经过它。
4. **`HostError` 紧凑化**
   - `crate/sdk/plugin/src/host.rs` 的 `enum HostError`（8 个变体各带 `message: String` + `code`）改为 `pub struct HostError { pub kind: HostErrorKind, pub code: i32, pub message: Cow<'static, str> }`；静态文案（`NOT_ALLOWED_TEXT` 等）用 `Cow::Borrowed`，零堆分配；`Display` 的 `write!` 与 `From<HostError> for JsError` 的 `with_code` 行为不变。

## 三、测试

- `crate/sdk/plugin_sys/tests/layout.rs` 与 `probe.c`：对 `web0_pl_host_t`、`web0_pl_window_op_t`、`web0_pl_fn_desc_t`、`web0_pl_result_t` 的 `sizeof`/`offsetof` 逐字段对表。
- `embed/plugin/plugin_host_test.cc`：18 种窗口操作的正常/错误路径走 `window_op`；`abi_version` 或 `struct_size` 不等直接 `WEB0_PL_ERR_ABI`；删除“表尾缺字段仍工作”的用例。
- `crate/sdk/plugin/tests/value.rs`：窗口用例改走新 `Op` 路径，断言不再发生 `caller_get`（用 `plugin_test_host` 的 `take_ops`/探针计数）。

## 四、相对参考路径

- `./embed/include/web0_plugin.h`
- `./embed/plugin/plugin_env.cc`
- `./embed/plugin/host_service.cc`
- `./embed/plugin/plugin_host.cc`
- `./embed/plugin/plugin_context.cc`
- `./embed/plugin/window_op.h`
- `./crate/sdk/plugin_sys/src/lib.rs`
- `./crate/sdk/plugin_sys/tests/layout.rs`
- `./crate/sdk/plugin/src/host.rs`

## 五、验收标准与执行命令

- `grep -rn 'WEB0_PL_FIELD_END' embed/ crate/` 无输出；`grep -rn 'END_WINDOW\|window_entry' crate/sdk/plugin/src/` 无输出。
- `grep -c 'typedef web0_pl_status_t (\*web0_pl_window' embed/include/web0_plugin.h` 为 2（只剩 `web0_pl_window_cap_t` 与新的 `web0_pl_window_op_t`）。
- `abi_version != WEB0_PL_ABI_VERSION` 与 `struct_size != sizeof(...)` 在 `plugin_host_test.cc` 各有一条拒绝用例通过。
- 命令：`cargo test -p web0_plugin_sys -p web0_plugin -p web0_plugin_test_host`、`bun script/build.js web0:web0_plugin_host_test web0:web0_plugin_v8_test` 后跑对应测试二进制、`./test.sh`、`./sh/clippy.sh`。

### 甄别记录（2026-12-13）

- 分类 **A**：Rust 与 C++ 双侧改动，本机 macOS 增量构建 + 现有 out 目录的 `web0_plugin_host_test` 可验证。
- 核验成立：`embed/include/web0_plugin.h` 仍有 `WEB0_PL_FIELD_END`(`:46`) 与 18 个窗口函数指针（`web0_pl_window_create_t` … `web0_pl_window_set_t`，`web0_pl_host_t` 内 11 + 7 个字段），“a table that ends before … answers `WEB0_PL_ERR_ABI`”的段落在 header 里仍写了 4 处。
- 核验成立：`crate/sdk/plugin/src/host.rs` 有 24 个 `const END_*`（`:99-141`）、`fn window_entry`（`:145`）、`CallerKind::Unknown`（`:158`）；`Op::start`(`:1055`) 第一步是 `caller_raw(env)`；`enum HostError`(`:739`) 仍是 8 变体带 `String`。
- 核验成立：`embed/plugin/host_service.cc` 的 `StructOkay`(`:35`)/`CallerStructOkay`(`:64`)/`CallStructOkay`(`:70`)/`ResultStructOkay`(`:76`)；`plugin_host.cc:97,131` 的 `FnDesc` 探测；`plugin_context.cc:2037` 的 `web0_pl_future_t` 长度探测；`plugin_env.cc` 的 `WindowOptions`/`CallTake`/`ClosureDesc`/`BlockingDesc`/`ChannelDesc` 探测。
- 补充：审计漏了全套兼容夹具——`embed/plugin/example/plugin.c`（`short_desc` 部分描述符、`host->struct_size >= WEB0_PL_FIELD_END(…, add_method)` 分组探测、`WEB0_PL_ABI_MAJOR` 校验）、`crate/sdk/plugin_sys/tests/c/plugin.c`（`WEB0_PL_ABI_MAJOR` + `struct_size < WEB0_PL_FIELD_END` 的注册前检查）、`crate/sdk/plugin_sys/tests/c/probe.c`（打印 30 余处 `WEB0_PL_FIELD_END` 给 `layout.rs` 对表）、`embed/plugin/plugin_host_test.cc`（`WEB0_PL_FIELD_END` 既用于构造“截断即拒绝”的负例，也用于构造“部分表仍工作”的正例）。删宏后四个文件都必须改，已加入目标文件。
- 改写：`CallerKind::of` 当前有 `.unwrap_or(CallerKind::Unknown)`，删 `Unknown` 后签名从 `Option<CallerKind>` 改 `CallerKind`，`raw.kind` 非法时按 `ERR_ARG`（与 `struct_size` 精确校验后的前提一致），不再静默归类。
- 行号改符号：`host.rs:93-155` → 24 个 `const END_*` 与 `window_entry`；`host.rs:469-540` → `enum HostError`；`host.rs:647-805` → `Op::start` 的 18 分支；`host_service.cc:67-80,482` → `CallerStructOkay`/`CallStructOkay`/`ResultStructOkay` 及其调用点；`plugin_context.cc:2048` → `PluginContext::CallFuture`；`entry.rs:336-380` → `web0_plugin_main` 的长度探测段。
- 不做：不给 `web0_pl_window_op_t` 留“旧函数指针也保留一份”的过渡，不留 `WEB0_PL_ABI_MAJOR`。
- 文件重叠（先后）：本卡先于 `1803`/`1804`/`1805`/`1806`（同改 `host.rs`、`plugin_env.cc`、`entry.rs`）、先于 `1903`（`host_service.cc` 迁 Rust，先删兼容层再迁）、先于 `1904`（`plugin_host.cc`）、先于 `2003`（往 `web0_pl_host_t`/`FnDesc` 加 `keep_alive`/`cap` 字段，必须在精确 `struct_size` 定稿之后）、先于 `2402`（`plugin_sys` 的 `HandleSlot` 世代）。
