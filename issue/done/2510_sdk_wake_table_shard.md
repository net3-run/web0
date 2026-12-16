# 2510 SDK 侧 wake 表：will_wake 零克隆与分片

目标包: web0_plugin
目标文件: ./crate/sdk/plugin/src/host/ui.rs, ./crate/sdk/plugin/src/host/mod.rs, ./crate/sdk/plugin/tests/value.rs
前置依赖: 2401

## 一、闭环目标

每次窗口操作与 `run_on_ui` 的生命周期至少三次全局锁往返加两次 `Waker` 克隆：首次 poll 时登记克隆，UI 线程取走时再克隆一次，终态时删除；多轮 pending 时又无条件克隆。所有 JS 线程（主脚本、页面、worker、托盘）与 UI 线程共争一把进程级锁，拖拽时每次 `move` 都是一轮完整周期。2401 已把 C++ 侧的唤醒表分片扁平化，Rust 侧这张表是同形态的遗留。

## 二、核心设计与规范要求

1. `set` 改收 `&Waker`：表里的 waker 会唤醒同一个任务时直接返回，零克隆零替换。同任务重复 poll 是常态。
2. 表按 slot index 分 64 片，每片一把 `parking_lot::Mutex`，id 与 slot 的编码不变，与 2401 的 C++ 侧同形。
3. 登记时仍克隆一次，waker 要被表拥有；UI 线程取 waker 改成锁内 `take`、锁外唤醒，省一次克隆。

## 三、测试

- `value.rs` 的窗口组用例与 `plugin_test_host` 的唤醒用例不变。新增计数断言：同任务重复 poll 的 `Waker` 克隆为 0。新增 4 线程各 1000 次 `Call<()>` 的并发往返用例。

## 四、相对参考路径

- ./crate/sdk/plugin/src/host/ui.rs:252
- ./crate/sdk/plugin/src/host/ui.rs:274
- ./crate/sdk/plugin/src/host/ui.rs:359
- ./crate/sdk/plugin/src/host/mod.rs:502

## 五、验收标准与执行命令

- `cargo test -p web0_plugin`、`./test.sh`、`./sh/clippy.sh` 全过。

### 实现记录（2026-12-17）

#### 改法

`wake` 模块（`src/host/ui.rs`）整体重写，`Call`（`src/host/mod.rs`）与 `RunOnUi`（`src/host/ui.rs`）的调用点改收 `&Waker`：

- 分片（对应 2401 的 `WakeTable<T>`）：`SHARD_N = 64`（ui.rs:266），slot index 的低 6 位选片（`SHARD_MASK`/`SHARD_SHIFT`），每片一把 `parking_lot::Mutex<Shard>`（`shard()`，ui.rs:299，static 数组 const 初始化）。片内各留自己的 `slot_li`（该片的 slab 行，行号 = index >> 6，`row_of`）与 `free_li`；`register` 用 `next_shard()`（ui.rs:306，`AtomicUsize` Relaxed 轮转）分摊登记。id 与 slot 的编码不变：`id_of`/`slot_of` 原样（低 32 位 index+1，高 32 位 generation）。C++ 侧是 `id & 15` 对 id 分片，Rust 侧按本卡指定 64 片、按 slot index 分片，锁粒度同形：读写只锁一片。
- `register(&Waker)`（ui.rs:333）：登记仍克隆一次，waker 归表所有，其余不变。
- `set(id, &Waker)`（ui.rs:358）：generation 校验后先 `will_wake`——表内 waker 会唤醒同一任务（同 data 与 vtable）直接返回，零克隆零替换；不同才克隆换上。旧实现 `slot.waker.is_some()` 的守卫由 generation 校验承担（wake 取走后 `set` 要能补回）。
- `remove(id)`（ui.rs:381）：锁内清 waker 并把 generation +1，slot 回 `free_li` 恰好一次；重复 remove、remove 之后的迟到 set 与 wake 都被 generation 拒绝。
- `wake_of(ctx)`（ui.rs:402）：锁内 `slot.waker.take()`、锁外 `entry::guarded(|| waker.wake())`，省掉旧实现锁内克隆那一次；take 后的空槽由下一次 poll 的 `set` 补回（第一次 wake 已调度那次 poll，不丢唤醒）。
- 调用点：`mod.rs:475`、`mod.rs:504`（`Call::poll`）与 `ui.rs:139`、`ui.rs:193`（`RunOnUi::poll`）改为 `wake::register(cx.waker())` / `wake::set(this.ctx, cx.waker())`，不再 `.clone()`。

生命周期至少三次全局锁往返变为一片一把锁的三次：登记、取走、归还各只锁所在片。

#### 测试

`tests/value.rs` 新增（注册名断言列表同步加 `round_trip`、`waker_clones`；原窗口组用例与 `plugin_test_host` 的唤醒用例未动）：

- `repeated_polls_of_one_task_clone_no_waker`：导出 `waker_clones`，测试侧 `RawWaker` vtable 计数（静态 `WAKER_CLONES`，waker 的数据字即计数器地址，生产代码无计数器），同一 waker 三次 poll 一个 `Call<()>`，断言首次 poll 之后的克隆为 0。旧实现红（重复 poll 克隆 2 次），新实现绿。
- `four_threads_round_trip_window_calls_at_once`：4 线程各 1000 次 `Call<()>` 并发往返（focus/minimize/maximize/restore 每线程一种 op，导出 `round_trip` 在 host 状态锁内按 op 名找到本线程的 pending call，`complete_call` 后二 poll 读结果）。旧实现同样绿（0.62s），新实现绿（~0.5–0.7s）。审查记录在案：该用例抓不到丢失唤醒一类的缺陷——测试在 `complete_call` 后直接二次 poll，不靠 wake 推进；它能抓片锁死锁、答案错位与 token 泄漏。

#### 性能证据

临时基准 `tests/wake_bench.rs`（bench profile——release 的 `panic = "immediate-abort"` 与 cargo 对 test target 强制 unwind 会让 build-std 编出两套 std（E0152），根 Cargo.toml `[profile.bench]` 的注释即为此备；隔离 `CARGO_TARGET_DIR`，进程内 5 轮取最小，测后已删）：

- 同任务重复 poll 1,000,000 次：`Waker` 克隆数旧 1,000,000 → 新 1（首轮 register 的那一次；每轮 PENDING 的 wake 也不再克隆，改 take）。
- 同负载耗时（5 轮最小）：旧 15.07ms → 新 14.40ms（约 15ns/poll → 14ns/poll）。该负载由假 host `call_take` 的全局 state 锁主导（两实现相同），且测时机器在跑引擎构建，耗时差在噪声内；确定性收益是克隆 10^6 → 1 与并发下全局锁变 64 片锁。

#### 需甄别

- `crate/sdk/plugin/README.mdt` 与 `crate/sdk/plugin/i18n/zh/README.md` 在工作期间出现了非本卡所做的改动（i18n.site 语言徽章），本卡未动它们，也未还原。
- `cargo test --release -p web0_plugin` 因上述 build-std 双 std 问题无法直接作验收命令（仓库已知，非本卡引入）。
