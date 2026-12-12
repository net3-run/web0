# 1804 V8 Fast API 能力补齐、纯标量零开销快路径与 derive 宏去重

目标包: `embed/plugin`, `crate/sdk/plugin`, `crate/sdk/plugin_derive`
目标文件: `embed/plugin/fast_call.cc`, `embed/plugin/fast_call.h`, `crate/sdk/plugin/src/entry.rs`, `crate/sdk/plugin_derive/src/fast.rs`, `crate/sdk/plugin_derive/src/export.rs`, `crate/sdk/plugin_derive/src/meta.rs`
前置依赖: 1802

## 一、闭环目标

对标 `deno_core/ops/op2/dispatch_fast.rs`，补齐 `web0` 在 V8 Fast API 上的能力缺口并消除 fast call 自身的热路径开销，同时重构 `plugin_derive` 中重复的函数/方法展开代码：

1. 纯标量 V8 Fast Call 彻底绕开 `fast_env_of` + `enter_call` + `arena::enter` 包装开销（当前 `entry::fast_run` 每次 fast call 都要查 `GetCurrentContext()` + `ContextOf()` + 维护 TLS 帧）。
2. 补齐 Fast API 支持类型与场景：0 参函数、`bool`、原生 `kInt32`/`kUint32`、`TypedArray`/`ArrayBuffer` 零拷贝、以及 `Resource` 方法。
3. 将 `fast_call.cc` 的 `std::map<std::vector<web0_pl_tag_t>, ...>` 缓存替换为定长签名打包键 + 扁平哈希表。
4. 抽取 `plugin_derive/src/export.rs` 中函数与方法两套重复的代码生成逻辑为单一实现。

## 二、核心设计与规范要求

1. **纯标量 Fast Call 零宿主查表直通**
   - 当前 `crate/sdk/plugin/src/entry.rs:177-215` 的 `fast_run` 每次调用都执行 `host.fast_env_of((*opts).isolate)`（C++ 侧 `GetCurrentContext()` + `ContextOf()`）以及 `enter_call` + `arena::enter()`。
   - 拆分为两条路径：
     - **纯标量无错误路径**（参数/返回值仅含 `bool`/`i32`/`u32`/`f64` 且非 `Result`、不借用 `Env`、不涉及字符串转码）：直接调用 Rust 函数并返回值，**零 `fast_env_of`、零 TLS 写入、零 `arena::enter()`**，使 Turboshaft 内联调用真正逼近原生 C 函数调用成本。
     - **需抛错或转码路径**（返回 `Result` 或含 `&str`）：延迟到真正出错或 Latin-1 转码时才调 `fast_env_of` 获取 `Env` 抛异常，正常路径依然零 `GetCurrentContext()` 开销。
2. **补齐 V8 Fast API 类型与场景**
   - **0 参函数**：移除 `fast_call.cc:118-123` 与 `fast.rs:206` 对 `argc == 0` 的禁用，无参高频 getter 直接生成 `CFunction`。
   - **`bool` 与原生 `i32`/`u32`**：`fast_call.cc:24-35` 与 `fast.rs:36-46` 对 `bool` 映射 `kBool`，对精确 `i32`/`u32` 在启用严格/无损模式时直接映射 `kInt32`/`kUint32`（减少 JS→double→范围校验→int 的额外浮点转换，参考 `deno_core/ops/op2/dispatch_fast.rs:859`）。
   - **零拷贝字节缓冲**：支持 `Buf<'_>` / `&[u8]` 参数经 V8 Fast API `FastApiTypedArray<uint8_t>`（或 `kArrayBuffer`）零拷贝传入（参考 `deno_core/ops/op2/dispatch_fast.rs:642`）。
   - **`Resource` 方法 Fast Call**：放开 `fast_call.cc:118` 与 `export.rs:230` 对资源方法的禁用；接收者作为 `v8::Local<v8::Object>` 传入后直接从内部槽位 0 读 `HandleSlot*` 并校验 `type_id` 与借用标志，不再回退到慢路径 `RunEntry`。
3. **`fast_call.cc` 签名缓存扁平化**
   - `embed/plugin/fast_call.cc:82-95`：将 `std::map<std::vector<web0_pl_tag_t>, std::unique_ptr<FastInfo>>`（每次查表构造 `std::vector` 堆分配 + 红黑树遍历）改为将 `(ret_tag, argc, arg_tags[0..15])` 打包进固定小结构键（零堆分配）+ `absl::flat_hash_map`。
4. **去重 `plugin_derive/src/export.rs` 与优化 `meta.rs`**
   - `export.rs` 的 `expand`（L14–215）与 `method_tokens`（L340–480）共享一套 `emit_entry_and_desc(...)` 生成器（统一 tag 列表、arg_name 列表、rest 绑定、resource borrow 绑定与 `FnDesc` 构造），消除 ~180 行重复宏代码。
   - 检查 `meta.rs:21` 在 proc-macro 编译期通过全局 `Mutex<()>` 逐条写盘的逻辑，改为按需合并缓冲写入，减少编译期 IO 争用。

## 三、测试

- `crate/sdk/plugin_derive` 单测覆盖 0 参函数、`bool`、`i32`/`u32`、字节缓冲与 `Resource` 方法的 `FastPlan` 推导。
- `embed/plugin/plugin_host_test.cc` 增加 Turboshaft 热循环测试，验证上述新增形态全部命中 V8 Fast Call（`fast_entries()` 计数递增），且异常路径正确向 JS 抛出错误。

## 四、相对参考路径

- `embed/plugin/fast_call.cc`
- `embed/plugin/fast_call.h`
- `crate/sdk/plugin/src/entry.rs`
- `crate/sdk/plugin_derive/src/fast.rs`
- `crate/sdk/plugin_derive/src/export.rs`
- `crate/sdk/plugin_derive/src/meta.rs`

## 五、验收标准与执行命令

- 纯标量 Fast Call 热路径零 `fast_env_of` / `GetCurrentContext()` 调用。
- 0 参函数、`bool`、字节缓冲与 `Resource` 方法均支持 V8 Fast Call。
- `export.rs` 函数与方法共用一套描述与入口生成器。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。
