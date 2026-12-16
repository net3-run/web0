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
