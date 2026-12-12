# 1803 Rust SDK 异步零二次装箱、无分配 Waker 与可复用 Arena Slab

目标包: `crate/sdk/plugin`
目标文件: `crate/sdk/plugin/Cargo.toml`, `crate/sdk/plugin/src/async_.rs`, `crate/sdk/plugin/src/arena.rs`, `crate/sdk/plugin/src/task.rs`, `crate/sdk/plugin/src/host.rs`, `crate/sdk/plugin/src/function.rs`
前置依赖: 1801, 1802

## 一、闭环目标

对标 `deno_core` 的零开销异步驱动与热路径内存复用模型，消除 `web0_plugin` 在异步调用、字符串返回与阻塞任务中的高频堆分配：

1. 消除 `async fn` 每次调用的双重 `Box` 装箱。
2. 用静态 `RawWakerVTable` 取代每次 poll 的 `Arc<HostWaker>`。
3. `arena.rs` 的逐字符串 `Box<[u8]>` 改为线程局部可复用 bump slab。
4. `Blocking`/`RunOnUi` 各自两次堆分配合并为一次。

## 二、核心设计与规范要求

1. **消除 `async_.rs` 双重装箱**
   - 现状：`FutureState<F> { future: Option<Pin<Box<F>>>, waker: Option<Waker> }`，`to_slot_result` 先 `Box::new(PluginFuture { … })`，再 `future: Some(Box::pin(future))` —— 两次堆分配。
   - 改为 `FutureState<F> { future: Option<F>, waker: Option<Waker> }`。`PluginFuture<F>` 由 `Box::into_raw` 固定，地址不再变，`poll` 里用 `unsafe { Pin::new_unchecked(&mut block.state.future) }` 投影 `Pin<&mut F>`（`F: !Unpin` 时安全，因为整个块不移动）；`Poll::Ready` 时 `take()` 原地析构。
2. **零分配 `RawWaker` 替代 `Arc<HostWaker>`**
   - 现状：`FutureState::waker` 每次新 poll 用 `Waker::from(Arc::new(HostWaker { ctx, wake }))`。
   - 改为 `RawWakerVTable`：把 `HostWaker { ctx: u64, wake: unsafe extern "C" fn(u64) }` **内联**在 `FutureState` 里（`Option<HostWaker>`），`RawWaker { data: &state.waker as *const HostWaker as *const (), vtable }`。`clone` 复制指针、`wake`/`wake_by_ref` 直接调 `wake(ctx)`、`drop` 空操作。`ctx + fn` 两个值装不进一个 `*const ()`，不要试图把 `ctx` 编码进 `data`。
   - 生命周期与现在等价：宿主保证 `wake`/`ctx` 在 future 落定或上下文关闭前有效，块本身由宿主 `drop` 释放；`HostWaker` 内联后不需要引用计数。
3. **可复用 Bump Slab 替代 `Vec<Box<[u8]>>`**
   - 现状：`RETAIN: RefCell<Vec<Box<[u8]>>>`，`retain`/`retain_latin1` 每次 `into()` 一个独立堆块，外层 `Frame::drop` 不清空（只递减 `DEPTH`）。
   - 改为 `thread_local` 分块 bump slab：`Slab { chunk_li: Vec<Box<[u8]>>, at: usize, used: usize }`，`alloc(len)` 在 `used + len <= at` 时切当前块，否则 push 一个 `max(64 * 1024, len)` 的新块；返回切片的指针在块内稳定（块本身不 realloc）。`Frame::drop` 在 `DEPTH` 归零时把 `used` 归 0（不释放块），`chunk_li` 超过 8 块时裁掉多余块。最外层 `enter()` 不再 `clear()` 一个 `Vec<Box<[u8]>>`。
   - `retain_latin1` 保持先算长度再直接写 slab（去掉中间的 `Vec::with_capacity` + `into()` 两次分配）；**不要**加 `bytes.is_ascii()` 短路——唯一调用方 `entry::fast_text` 已在 `:249` 先判 ASCII 并直接返回 V8 的字节，本函数只会收到含非 ASCII 字节的切片。
4. **`Blocking`/`RunOnUi` 单次分配并去 poison 防御**
   - `task.rs`：现状 `Arc<Shared<R>>`（一次分配）+ `Box<Call<F, R>>`（一次分配）。改为一个 `Arc<Call<F, R>>`（`Call { f: Option<F>, inner: Mutex<Inner<R>> }`），宿主拿到 `Arc::into_raw` 的指针，`drop` 用 `Arc::from_raw`；future 持有同一 `Arc` 的 clone 读结果，取消路径由引用计数自然收尾。
   - `host.rs` 的 `RunOnUi`：现状 `Arc<Mutex<Option<Result<…>>>>` + `Box<UiBlock<F, R>>`。改为一个 `Arc<UiBlock<F, R>>`，`UiBlock { f: Option<F>, out: Mutex<Option<Result<R, JsError>>> }`，`run_ui`/`drop_ui` 走 `Arc::from_raw`，future 持 clone。
   - `task.rs`、`host.rs`、`function.rs` 的 `std::sync::Mutex` 统一换 `parking_lot::Mutex`，删 `unwrap_or_else(|poison| poison.into_inner())` 与 `lock_or_poison`（`host.rs` 的 `fn lock_or_poison` 整个删掉，`host.rs:1830` 起的测试模块里那套 `Mutex<Table>` 同步换掉）。
   - `crate/sdk/plugin/Cargo.toml` 加 `parking_lot.workspace = true`（依赖由 1801 上提到工作区），并改 `task.rs`/`function.rs` 头注释里“The crate links nothing beyond `web0_plugin_sys`”的说法。

## 三、测试

- 嵌套调用（`DEPTH > 1`）与跨 64KB 块扩容后，外层已返回的字符串切片地址不变、内容完整；最外层 `Frame::drop` 后同一块被复用（断言 `chunk_li` 长度不增长）。
- `async fn` 的 `RawWaker` 在 `wake`/`wake_by_ref`/`clone` 多次调用与 future 提前 drop 下的内存安全（`cargo miri test -p web0_plugin --test value` 能跑的部分跑，跑不了的用 ASan 覆盖）。
- `spawn_blocking` 与 `run_on_ui` 在正常完成、返回错误、闭包 panic、future 提前 drop 四条路径下无泄漏（`plugin_test_host` 的 `take_ops`/`res_slot` 计数）。

## 四、相对参考路径

- `./crate/sdk/plugin/src/async_.rs`
- `./crate/sdk/plugin/src/arena.rs`
- `./crate/sdk/plugin/src/task.rs`
- `./crate/sdk/plugin/src/host.rs`
- `./crate/sdk/plugin/src/function.rs`

## 五、验收标准与执行命令

- `grep -n 'Pin<Box<F>>\|Arc<HostWaker>\|Waker::from' crate/sdk/plugin/src/async_.rs` 无输出。
- `grep -rn 'std::sync::Mutex\|sync::Mutex\|lock_or_poison\|into_inner()' crate/sdk/plugin/src/` 无输出（测试模块除外，一并改）。
- `grep -c 'Box<\[u8\]>' crate/sdk/plugin/src/arena.rs` 为 0（只剩 slab 的 `Vec<Box<[u8]>>` 块本身）。
- 命令：`cargo test -p web0_plugin -p web0_plugin_test_host`、`./test.sh`、`./sh/clippy.sh`。

### 甄别记录（2026-12-13）

- 分类 **A**：纯 Rust SDK 内部改动，`cargo test`/`cargo miri` 即可验证。
- 核验成立：`async_.rs` 的 `FutureState.future` 是 `Option<Pin<Box<F>>>`(`:56`)，`to_slot_result` 同时 `Box::new`(`:200`) 与 `Box::pin`(`:209`)；`HostWaker` 经 `Waker::from(Arc::new(…))`(`:68`) 每次 poll 分配；`Op::start` 之后 `enter_call` + `arena::enter` 照旧。
- 核验成立：`arena.rs` 的 `RETAIN: RefCell<Vec<Box<[u8]>>>`(`:15`)，`enter` 只在最外层 `clear()`，`retain_bytes` 每次 `Box<[u8]>`。
- 核验成立：`task.rs` 的 `Arc<Shared<R>>`(`:69`) + `Box::into_raw(Box::new(Call))`(`:234`)，`Shared::lock` 用 `unwrap_or_else(|poison| poison.into_inner())`(`:60`)；`host.rs` 的 `UiOut = Arc<Mutex<Option<…>>>`(`:1355`) + `Box::new(UiBlock)`(`:1477`) 与 `lock_or_poison`(`:1964`)；`function.rs` 的 `ChannelInner` 也是 `Mutex`(`:423`)。
- 改写：审计说“把 `ctx: u64` 直接编码进 `RawWaker.data: *const ()`”——`data` 是一个指针宽，装不下 `ctx` 与 `wake` 两个值；改为指向内联在块里的 `HostWaker`。
- 改写：审计说“`retain_latin1` 先检查 `is_ascii` 走零拷贝”——`entry::fast_text`(`:249`) 已经先判 ASCII 并 `str::from_utf8_unchecked` 直接返回 V8 的字节，`retain_latin1` 只会在含非 ASCII 字节时被调到，加这条是死代码。
- 改写：审计说“合并 `Arc<Shared>` + `Box<Call>` 两块堆内存”——`Arc` 的存在是因为宿主 `drop(data)` 后 future 仍要读结果；合并的正确形态是让宿主 `data` 就是 `Arc::into_raw` 的指针（`drop` 用 `Arc::from_raw`），不是把 `Arc` 去掉。
- 新增：`parking_lot` 会成为 `web0_plugin` 的**第一个第三方依赖**，与 `task.rs`/`function.rs` 头注释“The crate links nothing beyond `web0_plugin_sys`”相冲，必须同步改注释；若评审认为插件 cdylib 要保持零第三方依赖，则本卡这一条退化为“保留 `std::sync::Mutex` 的 poison 读取，但把 `lock_or_poison` 收成 `function.rs`/`task.rs`/`host.rs` 共用的一份”——不再重复三份。
- 行号改符号：`async_.rs:55-88,186` → `FutureState`/`to_slot_result`；`async_.rs:35-73` → `HostWaker`/`FutureState::waker`；`arena.rs:13-74` → `RETAIN`/`enter`/`retain`/`retain_latin1`；`task.rs:34-122` → `Shared`/`Call`/`spawn`；`host.rs:956-1020` → `UiOut`/`RunOnUi`/`run_ui`。
- 文件重叠（先后）：本卡在 `1802`（`host.rs` 的 C ABI 层）之后、`1806`（`host.rs` 拆目录）之前；`2202` 的 Latin-1 SIMD 在 `arena.rs` 上晚于本卡的 slab 结构；`2303` 改 `function.rs` 的 `Channel` 双重分配，晚于本卡的 Mutex 替换；`2402` 改 `host.rs`/`handle.rs` 的借用路径，晚于本卡；`1807` 的 feature 裁剪依赖本卡的 `Cargo.toml` 定稿。
