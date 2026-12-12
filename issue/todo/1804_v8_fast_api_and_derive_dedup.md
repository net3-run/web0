# 1804 V8 Fast API 能力补齐、纯标量零宿主查表快路径与 derive 宏去重

目标包: `embed/plugin`, `crate/sdk/plugin`, `crate/sdk/plugin_derive`, `embed/BUILD.gn`
目标文件: `embed/plugin/fast_call.cc`, `embed/plugin/fast_call.h`, `crate/sdk/plugin/src/entry.rs`, `crate/sdk/plugin_derive/src/fast.rs`, `crate/sdk/plugin_derive/src/export.rs`, `crate/sdk/plugin_derive/src/meta.rs`, `crate/sdk/plugin/tests/value.rs`, `embed/BUILD.gn`
前置依赖: 1802

## 一、闭环目标

对标 `deno_core/ops/op2/dispatch_fast.rs`，补齐 `web0` 在 V8 Fast API 上的能力缺口，消除 fast call 自身的热路径开销，并重构 `plugin_derive` 中重复的函数/方法展开代码：

1. 纯标量 fast call 彻底绕开 `fast_env_of` + `enter_call` + `arena::enter`。
2. 补齐 0 参函数与 `Resource` 方法的 fast call。
3. `fast_call.cc` 的签名缓存从 `std::map<std::vector<tag>>` 换成定长打包键 + `absl::flat_hash_map`。
4. 抽取 `export.rs` 函数与方法两套重复的入口/描述符生成器。

## 二、核心设计与规范要求

1. **纯标量 Fast Call 零宿主查表直通**
   - 现状：`entry::fast_run` 第一件事是 `host.fast_env_of((*opts).isolate)`（C++ 侧 `GetCurrentContext()` + `ContextOf()`），随后无条件 `enter_call` + `arena::enter`。
   - `FastPlan`（`fast.rs`）增加静态判定 `plain`：无 `Env` 参数、返回非 `Result`、参数与返回只含 `i32`/`u32`/`f64`/`()`。`plain` 成立时 derive 生成一个直接调函数的入口：不取 `host_table()`、不调 `fast_env_of`、不 `enter_call`、不 `arena::enter`，也没有 `zero` 兜底值。
   - 非 `plain` 但只需 arena 的（含 `&str` 参数、无 `Result`）仍进 `arena::enter`，不取 `Env`。
   - 返回 `Result` 的：正常路径不取 `Env`，只在 `Err` 分支调一次 `fast_env_of` 再 `throw`，`fast_run` 里把 `env_of` 移到错误分支。
2. **补齐 Fast API 形态**
   - **0 参函数**：删 `fast_call.cc` 的 `if (desc->argc == 0) return false;` 与 `fast.rs` 的 `spec.arg_li.is_empty()` 拒绝。0 参签名是 `[kV8Value, kCallbackOptionsType]`，非空，`arg_li.empty()` 的兜底保留给“tag 不支持”。
   - **`Resource` 方法**：删 `fast_call.cc` 的 `if (method) return false;` 与 `export.rs`（`expand_impl`/`method_tokens`）的 “a method of a resource takes no fast entry”。接收者已经是签名里的第一个 `kV8Value` 实参（`v8::Local<v8::Value>`），入口把它转 `Local<Object>`、读内部槽位 0 的 `HandleSlot*`，按 `RunEntry` 同一套检查 `type_id` 与借用标志；仅允许参数/返回为标量的方法，带 `&T`/`&mut T` 或 `&str` 的方法仍留慢路径。
   - 不补 `bool` 与 `kInt32`/`kUint32` 实参、不补字节缓冲：见甄别记录。
3. **`fast_call.cc` 签名缓存扁平化**
   - 现状：`using FastInfoLi = std::map<std::vector<web0_pl_tag_t>, std::unique_ptr<FastInfo>>`，每次 `FastOf` 都构造一个 `std::vector` 再走红黑树。
   - 改为 `struct FastKey { web0_pl_tag_t ret; uint32_t argc; web0_pl_tag_t arg[WEB0_PL_MAX_ARGS]; }`（`operator==` + 一个 `AbslHashValue`），`absl::flat_hash_map<FastKey, std::unique_ptr<FastInfo>>`；`FastInfo` 的 `arg_li` 仍在堆上（`v8::CFunctionInfo` 要稳定地址）。`embed/BUILD.gn` 的 `source_set("plugin_host")` 加 `//third_party/abseil-cpp`。
4. **`plugin_derive` 去重**
   - `export.rs` 的 `expand`（`#[export] fn`）与 `method_tokens`（`#[export] impl` 的方法）各写一遍 tag 列表、`arg_name_li`、`rest` 绑定、resource 借用绑定、`FnDesc` 构造与 fast entry 生成。抽成单一 `emit_entry_and_desc(...)`，两处只做“谁的名字、谁的 receiver 偏移”的差异。
   - `meta.rs` 不动写盘策略：一次 `#[export]` 展开就是一次 proc-macro 调用，进程里没有“编译结束”的收尾钩子，合并缓冲无法定义 flush 点；单条 `append` 已是编译期 O(1)。`WRITE` 换成 `parking_lot::Mutex`（与 1803 同一工作区依赖）只为删掉 `unwrap_or_else(|poison| poison.into_inner())`，`plugin_derive/Cargo.toml` 加 `parking_lot.workspace = true`。

## 三、测试

- `crate/sdk/plugin/tests/value.rs`：现有 `a_fast_entry_answers_the_call` 用 `fast_opts(fast_isolate())`；新增一条用**非** `fast_isolate()` 的 isolate 调纯标量入口，断言仍返回真实值（现在会返回 `zero`，这正是“不再查 `fast_env_of`”的可执行证据）。
- 复用 `count_allocations`，断言纯标量 fast call 零分配。
- `crate/sdk/plugin_derive` 的 `trybuild` 用例：0 参 `#[export(fast)]` 现在通过；`Resource` 方法 `#[export(fast)]` 现在通过；带 `&T` 的方法仍是 `fast` 的编译错误。
- `embed/plugin/plugin_host_test.cc`：`fast_entries()` 计数在 Turboshaft 热循环里递增，覆盖 0 参与方法；错误路径仍把异常抛到 JS。

## 四、相对参考路径

- `./embed/plugin/fast_call.cc`
- `./embed/plugin/fast_call.h`
- `./crate/sdk/plugin/src/entry.rs`
- `./crate/sdk/plugin_derive/src/fast.rs`
- `./crate/sdk/plugin_derive/src/export.rs`
- `./crate/sdk/plugin_derive/src/meta.rs`
- `./crate/sdk/plugin/tests/value.rs`
- `./engine/src/v8/include/v8-fast-api-calls.h`

## 五、验收标准与执行命令

- `grep -n 'argc == 0' embed/plugin/fast_call.cc` 无输出；`grep -n 'if (method)' embed/plugin/fast_call.cc` 无输出；`grep -n 'takes no fast entry' crate/sdk/plugin_derive/src/` 无输出。
- `grep -n 'std::map<std::vector' embed/plugin/fast_call.cc` 无输出，`absl::flat_hash_map` 出现。
- `grep -c 'fn emit_entry_and_desc' crate/sdk/plugin_derive/src/export.rs` 为 1。
- 命令：`cargo test -p web0_plugin -p web0_plugin_derive`、`cargo test -p web0_plugin --test value`、`bun script/build.js web0:web0_plugin_host_test` 后跑该二进制、`./test.sh`、`./sh/clippy.sh`。

### 甄别记录（2026-12-13）

- 分类 **A**：C++ 侧改动只碰 `embed/plugin/fast_call.cc` 与 GN 依赖，本机 macOS 增量构建 + 现有 `web0_plugin_host_test` 可验证。
- 核验成立：`fast_run`(`entry.rs:183`) 首行取 `host.fast_env_of`(`:190`)，随后 `enter_call` + `arena::enter`(`:212-218`) 无条件执行；`fast_call.cc` 的 `FastOf` 有 `if (method) return false;`(`:118`) 与 `if (desc->argc == 0) return false;`(`:122`)；`fast.rs` 的 `fast_sig` 拒绝空参数表(`:205`)与 resource 借用(`:212`)；`export.rs` 的 `expand_impl` 与方法生成重复拒绝 “a method of a resource takes no fast entry”(`:256`、`:301`)。
- 核验成立：`FastInfoLi` 是 `std::map<std::vector<web0_pl_tag_t>, std::unique_ptr<FastInfo>>`(`:91-92`)；`export.rs` 的 `expand`(`:16`) 与 `method_tokens`(`:376`) 各写一遍描述符与入口。
- **删除**：审计要求“`bool` 映射 `kBool`”。`v8::CTypeInfo::Type::kBool` 按真值转换任意 JS 值，而慢路径 `SlotFromValue` 的 `WEB0_PL_TAG_BOOL` 分支对非 `IsBoolean` 直接 `ThrowType`（`plugin_env.cc:1785`）；`fast.rs` 的 `Form::Bool` 拒绝注释已经把理由写死。补 `kBool` 会让 `f(1)` 在两条路径上给出不同结果，不补。
- **删除**：审计要求“精确 `i32`/`u32` 映射 `kInt32`/`kUint32`”。慢路径对非整数/越界 `ThrowType`/`ThrowRange`（`plugin_env.cc:1792` 起），`kInt32` 会按 `ToInt32` 截断，同样是语义分叉；现有 f64 + 入口自检正是为了“V8 cuts nothing behind its back”。不补。
- **删除**：审计要求“`TypedArray`/`ArrayBuffer` 零拷贝经 `FastApiTypedArray<uint8_t>`”。本仓钉的 V8 161 的 `v8-fast-api-calls.h` 里 `CTypeInfo::Type` 没有 typed array/array buffer 项，也没有 `FastApiTypedArray`（`grep -rn 'FastApiTypedArray' engine/src/v8/include` 无输出）。`&[u8]` 参数继续走慢路径。
- 改写：审计说“0 参函数移除 `fast_call.cc:118-123` 与 `fast.rs:206` 的禁用，直接生成 `CFunction`”——0 参的签名不是空表（`kV8Value` + `kCallbackOptionsType`），`FastOf` 的 `arg_li.empty()` 兜底仍需保留给“tag 不支持”的情况，只删 `argc == 0` 那一条。
- 改写：`Resource` 方法的接收者只能以 `kV8Value`（`v8::Local<v8::Value>`）到达，`FastOf` 本来就把它放在第一个参数位；本卡写明从它取内部槽位，不再要求 V8 提供 `Local<Object>` 形参。
- 改写：审计说“`meta.rs:21` 改为按需合并缓冲写入”——proc-macro 展开之间没有收尾钩子，合并缓冲没有 flush 点；本条改为“去 poison 防御”，并把合并写盘判为不可实现。
- 行号改符号：`entry.rs:177-215` → `entry::fast_run`；`fast_call.cc:118-123` → `FastOf` 的 `argc`/`method` 拒绝；`fast_call.cc:82-95` → `FastInfoLi`/`InfoLi`；`fast.rs:36-46` → `Form::c_type`；`fast.rs:206` → `fast_sig` 的空参数拒绝；`export.rs:230` → `expand_impl` 的方法拒绝。
- 文件重叠（先后）：本卡在 `1802`（`entry.rs` 的 ABI 层、`plugin_host.cc` 填表）之后、`1806`（`plugin_env.cc`/`export.rs` 附近的结构拆分）之前；`2003` 往 `FnDesc` 加 `cap` 字段、`export.rs` 加 `#[export(cap)]` 解析，晚于本卡的去重（共用 `emit_entry_and_desc` 加一个字段）；`2303` 改 `convert.rs`/`function.rs`，与本卡无同文件。
