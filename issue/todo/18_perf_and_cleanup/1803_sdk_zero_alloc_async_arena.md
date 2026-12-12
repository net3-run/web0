# 1803 Rust SDK 异步零二次装箱、无分配 Waker 与可复用 Arena Slab

目标包: `crate/sdk/plugin`
目标文件: `crate/sdk/plugin/src/async_.rs`, `crate/sdk/plugin/src/arena.rs`, `crate/sdk/plugin/src/task.rs`, `crate/sdk/plugin/src/host.rs`, `crate/sdk/plugin/src/function.rs`
前置依赖: 1802

## 一、闭环目标

对标 `deno_core` 的零开销异步驱动与热路径内存复用模型，消除 `web0_plugin` 在异步调用、字符串返回、UI 线程派发与阻塞任务中的高频堆分配和锁毒化防御代码：

1. 消除 `async fn` 每次调用的双重 `Box` 装箱与 `Arc<HostWaker>` 堆分配。
2. 将 `arena.rs` 的逐字符串 `Box<[u8]>` 堆分配改造为线程局部可复用 bump slab，并补齐 Latin-1 的 ASCII 零拷贝直通路径。
3. 合并 `Blocking` / `RunOnUi` 的多重堆分配，并将 SDK 内部 `std::sync::Mutex` 统一替换为 `parking_lot::Mutex`（彻底删除 `.unwrap_or_else(|e| e.into_inner())` poison 防御回退）。

## 二、核心设计与规范要求

1. **消除 `async_.rs` 双重 `Box` 装箱**
   - 当前 `crate/sdk/plugin/src/async_.rs:55-88,186` 在 `Box::new(PluginFuture)` 内又嵌套了 `Option<Pin<Box<F>>>`，每次 `async fn` 触发 2 次堆分配与 2 层指针跳转。
   - 改为 `PluginFuture<F>` 直接内联持有 `future: Option<F>`（`PluginFuture` 本身经 `Box::into_raw` 固定在堆上永不移动，直接在 `poll` 内通过 `Pin::new_unchecked` 投影轮询，完成时设 `None` 原地析构），每次异步调用严格 1 次堆分配。
2. **零分配 `RawWaker` 替代 `Arc<HostWaker>`**
   - 当前 `async_.rs:35-73` 每次 `poll` 构造 `Arc<HostWaker>` 进行堆分配与原子引用计数操作。
   - 改为手写静态 `RawWakerVTable`，将 `ctx: u64`（或指向宿主 `sys::Waker` 槽位的非拥有指针）直接编码进 `RawWaker` 的 `data: *const ()`：`clone` 仅按值复制指针、`wake`/`wake_by_ref` 直接回调宿主 `wake_fn`、`drop` 为空操作，实现真正的零分配、零原子计数的 `Waker`。
3. **可复用 Bump Slab 替代 `Vec<Box<[u8]>>` Arena**
   - 当前 `crate/sdk/plugin/src/arena.rs:13-74` 使用 `RETAIN: RefCell<Vec<Box<[u8]>>>`，每次从 Rust 返回 `String` 或转码 Latin-1 都触发独立堆分配并在 `Frame::drop` 逐个 `free`。
   - 改为 `thread_local` 可复用分块 bump arena（如 `Vec<Vec<u8>>` 固定 4KB/16KB slab 链，或单 `Vec<u8>` 仅在未扩容时返回稳定切片，扩容时新开 slab 保证历史返回切片指针不悬垂）；最外层 `Frame::drop` 仅将各 slab `clear()` 复位游标而不归还操作系统（超过阈值如 256KB 时才裁剪多余 slab），使稳态字符串返回零 `malloc`/`free`。
   - `retain_latin1` 先检查 `bytes.is_ascii()`，纯 ASCII 直接返回原切片指针（与 `entry::fast_text` 统一，避免无意义拷贝与二次遍历）。
4. **合并 `Blocking`/`RunOnUi` 分配并改用 `parking_lot::Mutex`**
   - `crate/sdk/plugin/src/task.rs:34-122`（`Blocking`）与 `host.rs:956-1020`（`RunOnUi`）当前分别分配 `Arc<Shared>` + `Box<Call>` 两块堆内存；将闭包与结果状态合并进单次分配结构（使用 `ManuallyDrop`/状态枚举在执行完成后原地替换为结果），减少 50% 分配次数。
   - `task.rs`、`host.rs`、`function.rs` 中的 `std::sync::Mutex` 统一改为 `parking_lot::Mutex`（已在工作区依赖树中，单字节无毒化锁，无系统调用快速路径），彻底清理所有 `.unwrap_or_else(|e| e.into_inner())` 防御式 poison 处理。

## 三、测试

- 单元测试验证嵌套调用（`DEPTH > 1`）与跨 slab 扩容后，外层已返回的字符串切片地址保持有效且内容完整，且 `Frame::drop` 后内存复用到同一 slab。
- 单元测试验证 `async fn` 的 `RawWaker` 在 `wake`、`wake_by_ref`、`clone` 多次调用及提前取消/析构下的内存安全（Miri 或 ASan 友好）。
- 单元测试验证 `spawn_blocking` 与 `run_on_ui` 在正常完成、返回错误、闭包 panic 及 Future 提前 drop 四种路径下无泄漏。

## 四、相对参考路径

- `crate/sdk/plugin/src/async_.rs`
- `crate/sdk/plugin/src/arena.rs`
- `crate/sdk/plugin/src/task.rs`
- `crate/sdk/plugin/src/host.rs`
- `crate/sdk/plugin/src/function.rs`

## 五、验收标准与执行命令

- `async_.rs` 不再出现 `Pin<Box<F>>` 与 `Arc<HostWaker>`；`arena.rs` 稳态调用零 `Box<[u8]>` 分配。
- `crate/sdk/plugin/src/` 中零 `std::sync::Mutex` 毒化回退代码。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。
