# 0305 二进制：同步与异步零拷贝缓冲

目标包: embed, web0_plugin
目标文件: ./embed/include/web0_plugin.h, ./embed/plugin/buffer.h, ./embed/plugin/buffer.cc, ./embed/plugin/plugin_env.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_context.cc, ./embed/plugin/plugin_host.cc, ./embed/plugin/handle_test.cc, ./embed/plugin/plugin_host_test.cc, ./embed/plugin/example/plugin.c, ./embed/BUILD.gn, ./crate/sdk/plugin/src/buffer.rs, ./crate/sdk/plugin/src/env.rs, ./crate/sdk/plugin/src/convert.rs, ./crate/sdk/plugin/src/lib.rs, ./crate/sdk/plugin/tests/value.rs, ./crate/sdk/plugin/tests/fn_li.rs, ./crate/sdk/plugin/README.md, ./crate/sdk/plugin_sys/src/lib.rs, ./crate/sdk/plugin_sys/tests/layout.rs, ./crate/sdk/plugin_sys/tests/c/probe.c, ./crate/sdk/plugin_sys/README.md
前置依赖: 0303, 0304

## 一、闭环目标

JS 的 `Uint8Array` / `ArrayBuffer` 进 Rust 是零拷贝借用；Rust 交给 JS 的字节是宿主在 V8 沙箱内分配的 backing store，插件原地填好再提交，仍是一次拷贝也不做。异步场景下把 backing store 钉住，future 跨轮询与后台线程时内存不悬垂。

## 二、核心设计与规范要求

1. 同步借用 `Buf<'scope>`（只读，`&[u8]`）与 `MutBuf<'scope>`（可写，`&mut [u8]`）。参数标签分别是 `buf` 与追加的 `buf_mut`。宿主取 `ArrayBuffer`/`ArrayBufferView` 的 backing store，保留 `std::shared_ptr<v8::BackingStore>` 到本次调用结束，把 `Data() + ByteOffset` 与 `ByteLength` 填进参数槽；`len == 0` 时给空切片（null 指针），不构造空指针切片。寿命只有这一次同步调用，`'scope` 在类型系统上挡住跨调用。`TAG_BUF` 也拒绝 `SharedArrayBuffer` 与其视图：别的线程可以改它的字节。
2. `MutBuf` 的宿主检查：拒绝 `SharedArrayBuffer`、已 detach、不可变、以及用户可 resize 的缓冲——别的线程或 JS 能在借用期内改写会破坏 Rust 的独占引用。借用按 store 记在 `BufferTable` 的调用帧里：共享可多次、独占只能一次，任一方向冲突都拒绝；`TAG_BUF` 也要登记共享借用，所以同一 store 的 `&[u8]` 与 `&mut [u8]` 不能共存。参数封送是 `SlotFromValue`，它只会返回 bool：失败时在 env 上抛 `TypeError`，入口以 `THROW` 结束，所以 JS 看到的是 TypeError，`ERR_BORROW` 是宿主内部与真宿主测试的口径。文档要求持有 `MutBuf` 期间不要调用 `obj_get`/`arr_get`/`obj_set`/`arr_set`：这些会跑 getter/proxy trap，页面代码可以在那一刻 `transfer()`/`resize()`。
3. 返回字节：宿主先分配，插件再填，最后提交。`buf_alloc(env, len)` 用 `v8::ArrayBuffer::NewBackingStore(isolate, len, kZeroInitialized, kReturnNull)` 在沙箱内分配**清零**的字节（整块会交给 JS，可能先被读），返回 `{data, token}`；插件的 `OwnedBuf` 用 `as_mut_slice()` 原地写；`buf_commit(env, token, len, out)` 要求 `len == 分配长度`，用 `v8::ArrayBuffer::New(isolate, std::move(store))` 包成 `Uint8Array`，`u8.buffer.byteLength` 因此正好是填的字节数。未提交就 drop 的走 `buf_abort(env, token)`，上下文关闭时宿主也清理未提交的分配。
4. 不能原地写、手上已有一块 Rust 字节（`Vec<u8>`、`Box<[u8]>`、`String`）时用 `buf_new(env, data, len, out)`：宿主在沙箱内分配并拷贝一次，返回同样的 `Uint8Array`；`OK` 之后由宿主释放，插件释放自己的那份。`OwnedBuf::new` 当场走 `buf_alloc`，从 `Vec<u8>`/`Box<[u8]>` 构造的走 `buf_new`；后者提交后仍保留自己的 `Vec`，提交前取出的切片不会悬垂。`OwnedBuf` 不实现 `Deref`/`DerefMut`，只有 `as_slice(&self)`/`as_mut_slice(&mut self)`，`ToJs(&self)` 不会把字节从值里挪走。
5. **沙箱约束**：构建开了 `V8_ENABLE_SANDBOX`，`ArrayBuffer::NewBackingStore(void*, len, deleter, data)` 对外部指针直接 `ApiCheck` 失败（`./engine/src/v8/src/api/api.cc:9377`）。所以不做「插件分配的堆内存交给 V8」；外部 backing store 只在关掉沙箱的构建里才谈。
6. 记账：ArrayBuffer 的字节由 V8 的 sweeper 自己记账（`./engine/src/v8/src/objects/backing-store.h:206`），不再用 `ExternalMemoryAccounter`，否则双记。资源（0304）仍用 0304 的账。
7. 异步钉住 `PinnedBuf`：`env.pin(value) -> PinnedBuf` 从 JS 的值取 `GetBackingStore()`，把它放进上下文的 pin 表（带代际的 id），返回 `{data, len, pin}`；`Drop` 只在它自己的上下文的调用里（`call_env() == owner`）调 `buf_unpin`，离开调用或换一个上下文 drop 的留在表里，等上下文关闭统一释放（0306 的 future 再决定是否 `Send`）。同一个 store 的 pin 与独占借用互斥：`buf_pin` 拒绝正在被独占借的 store，独占借用拒绝被 pin 的 store。JS 侧在钉住期间不得写入同一个缓冲，文档写明。
8. 字符串留在 0303：`&str` 由宿主保留 `Utf8Value` 到调用结束。单字节零拷贝、两字节转码的优化归 0307 的快速路径。
9. 不特化 `Vec<u8>`：`Vec<T>` 的转换是面向 JS 数组的泛型实现，`Vec<u8>` 仍是一个数字数组；二进制一律写 `Buf` / `MutBuf` / `OwnedBuf`。
10. 上下文的寿命：`buf_live(env)` 给插件一个引用 `web0_pl_buf_live_t*`，`buf_live_release` 归还，`buf_live_alive` 在上下文关闭之后仍然可读。`OwnedBuf` 与 `PinnedBuf` 各自持有引用：关闭之后读到空切片，`Drop` 不再调用宿主，因此「关闭后再读/再 drop」不会碰到已经释放的 store。宿主在 `BufferTable::Close` 里先把标记置死再释放 store。

## 三、测试

- 假宿主（`tests/value.rs`）扩展 `Value::Buf(at)`、`HostBuf`（字节、四个拒绝位与 pin 计数）、`FakeLive` 寿命块、待提交分配表、pin 表与 `buf_alloc`/`buf_commit`/`buf_abort`/`buf_new`/`buf_pin`/`buf_unpin`/`buf_live`/`buf_live_release`/`buf_live_alive`：
  - 只读 `Buf` 求和与空缓冲：入口内零分配由线程级计数分配器（`#[global_allocator]`）断言；
  - `MutBuf` 写入对宿主可见；四个拒绝位各报一次缺失（宿主不填槽）；空缓冲给空切片；
  - `OwnedBuf` 分配、填写、提交恰好一次；提交失败恢复所有权并由 `Drop` 走 abort；未提交 drop 走 abort；重复提交被拒；`len` 与分配不等时 commit 被拒且分配保留；从 `Vec<u8>`/`Box<[u8]>` 构造走一次拷贝且提交后字节仍在（取切片 → 提交 → 读切片）；
  - 分配被宿主拒绝时没有残留；`env.pin` 取出数据与 pin，`PinnedBuf` drop 解钉一次，重复 unpin 无副作用；pin 与 `MutBuf` 的 store 互斥（pin 后写被拒，读仍可）；`close_context` 之后 stashed `OwnedBuf`/`PinnedBuf` 读到 0，且 `Drop` 不再调宿主；在另一个 env 里 drop 的 stashed 分配不走 abort，留给上下文关闭；
  - 错误类型（`String` 传给 `Buf`/`MutBuf`）给出 `TypeError`，`MutBuf` 的消息是 "writable buffer"；`!Send` 用 `compile_fail` doctest 断言；
  - 描述符：`Buf<'_>` 是 `TAG_BUF`，`MutBuf<'_>` 是 `TAG_BUF_MUT`，返回 `OwnedBuf` 是 `TAG_VALUE` 的 JS 值。
- `embed/plugin/plugin_host_test.cc` + example 插件：注册一个带 `TAG_BUF_MUT` 参数的 `fill` 描述符，宿主接受；`TAG_BUF_MUT` 不作为返回标签。
- `embed/plugin/handle_test.cc` 直接测 `BufferTable`：共享多次、独占一次、两者互斥（同一 store 的 Buf + MutBuf）；嵌套调用只归还自己的借用；关闭后的表拒绝借用与分配；未知 token/pin 是无操作。
- `plugin_sys/tests/layout.rs` 与 `probe.c`：新标签、pin 类型、`buf_live` 三入口与全部新 typedef 逐字段对齐（bindgen、C99/C++ 编译与探针都跑）。
- 真实 V8 的 `ArrayBuffer`/`TypedArray`/`DataView`、detach/resize、沙箱内 alloc/commit、deleter 次数与线程、真正的 `BackingStore` pin 与独占借用的互斥、两个真实上下文的 Drop 归属、1 GB 求和、100 MB 返回、pin 跨 GC：归 0309 的宿主测试与 bench，0305 只在假宿主与 `BufferTable` 的状态机上验。
- `./test.sh`、`./sh/clippy.sh`、`bun script/build.js web0:web0 web0:web0_plugin_host_test` 全绿。

## 四、相对参考路径

- `./engine/src/v8/include/v8-array-buffer.h:110`（`EmptyDeleter`）
- `./engine/src/v8/include/v8-array-buffer.h:372`（`ArrayBuffer::New(isolate, shared_ptr)`)
- `./engine/src/v8/include/v8-array-buffer.h:390`（`NewBackingStore(isolate, len, ...)`）
- `./engine/src/v8/include/v8-array-buffer.h:198`（`GetBackingStore`）
- `./engine/src/v8/src/api/api.cc:9377`（沙箱下外部 backing store 的 `ApiCheck`）
- `./engine/src/v8/src/objects/backing-store.h:206`（backing store 的记账）
- `./engine/src/v8/src/heap/array-buffer-sweeper.cc:155`（后台释放与线程）

## 五、验收标准与执行命令

- ABI 升到 `0x00010004`：追加 `TAG_BUF_MUT`、`web0_pl_buf_pin_t`、`web0_pl_buf_live_t` 与宿主入口 `buf_alloc`、`buf_commit`、`buf_abort`、`buf_new`、`buf_pin`、`buf_unpin`、`buf_live`、`buf_live_release`、`buf_live_alive`；`host_check`、`plugin_sys`、`layout.rs`、`probe.c` 同步；`PluginHost::RegisterFn` 接受 `TAG_BUF_MUT` 参数、仍拒绝它作返回标签。
- `cargo test -p web0_plugin -p web0_plugin_sys -p web0_plugin_derive`、`./test.sh`、`./sh/clippy.sh` 通过。
- `bun script/build.js web0:web0 web0:web0_plugin_host_test` 通过，宿主测试全绿。
