# 2008 清除 sysinfo 分片 sleep 轮询与盲睡等待，改为 Condvar 单调度线程

目标包: `app/sysinfo`
目标文件: `app/sysinfo/src/bind.rs`, `app/sysinfo/src/sampler.rs`
前置依赖: 1507

## 一、闭环目标

`app/sysinfo/src/bind.rs` 有三处轮询/反模式：`sleep_until` 把定时等待切成 `WATCH_SLEEP_MAX = 250ms` 的 `thread::sleep` 片段轮询 `stop: AtomicBool`，`unwatch` 最坏延迟 250ms；`watch_fail` 在推送错误后盲睡 `WATCH_REPORT_GRACE = 250ms` 猜页面已消费；`watch_start` 每个 `watch` 新建一条 OS 线程。本卡改为 `parking_lot::Condvar::wait_until` 驱动的单共享调度线程 + 显式投递确认。

## 二、核心设计与规范要求

1. **单调度线程 + 最小堆 + `Condvar`**
   - 把 `watch_start` 的 per-watch `thread::Builder::spawn` 收成 1 条惰性启动的共享线程，内部按 `next_deadline` 维护 `BinaryHeap<Reverse<...>>`，`parking_lot::Mutex` + `parking_lot::Condvar`。
   - 空闲时 `Condvar::wait`；有任务时 `wait_until(earliest_deadline)`；`watch()`/`unwatch()` 改堆后 `notify_one()`，删除 `WATCH_SLEEP_MAX` 与 `sleep_until` 的切片轮询，`unwatch` 立即生效。
2. **删除 `WATCH_REPORT_GRACE` 盲睡**
   - `watch_fail` 改为等 `JsChannel` 的投递完成（`call_async` 的完成回调或带确认的推送原语）再释放通道，不再 `thread::sleep(250ms)`。
3. **测试同步去脆弱等待**
   - `app/sysinfo/tests/bind.rs` 的 `thread::sleep(10ms)` 轮询断言改为通道/`Condvar` 通知；`tests/sampler.rs` 的 `sysinfo::MINIMUM_CPU_UPDATE_INTERVAL` 等待属于采集语义，保留。

## 三、测试

- 多路周期（200ms/500ms/2000ms）共用一个调度线程准时触发；长周期 `watch` 的 `unwatch` <5ms 停止；异常路径错误准确送达且无 250ms 阻塞。
- `rg -n "thread::sleep" app/sysinfo/src/bind.rs` 零命中。

## 四、相对参考路径

- `app/sysinfo/src/bind.rs`
- `app/sysinfo/src/sampler.rs`
- `app/sysinfo/tests/bind.rs`

## 五、验收标准与执行命令

- `app/sysinfo/src/bind.rs` 删除 `WATCH_SLEEP_MAX`、`WATCH_REPORT_GRACE`、`sleep_until`、`watch_fail` 的 `thread::sleep`；任意数量 `watch` 只占 1 条后台线程。
- `unwatch` 由 `Condvar::notify_one` 即时唤醒，无 250ms 分片。
- 执行 `cargo test -p web0_app_sysinfo`、`./test.sh` 与 `./sh/clippy.sh`，均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做：`cargo test -p web0_app_sysinfo` 可验）。

- 前提核对：`bind.rs` 仍有 `const WATCH_SLEEP_MAX: Duration = 250ms`、`fn sleep_until(stop, deadline)` 的 `thread::sleep((deadline - now).min(WATCH_SLEEP_MAX))`、`const WATCH_REPORT_GRACE: Duration = 250ms` 与 `watch_fail` 的 `thread::sleep(WATCH_REPORT_GRACE)`；`watch_start` 仍 `thread::Builder::new().spawn`。1507 只是把长睡眠切成 250ms 片段，本卡才是去掉轮询。
- 已修：删掉行号（原 L645–664/L669–685/L740–778），改到 `sleep_until`/`watch_fail`/`watch_start`/`watch_run` 符号；`前置依赖` 从 1807 改为 1507，因为本卡不依赖 1807 的锁清理。
- 排序：1807 也改 `app/sysinfo/src/bind.rs`（锁竞争、`BTreeMap`、13 处 clone）；两卡同文件，先 1807 再做本卡，避免调度器改动与锁改动互相覆盖。
- 结论：保留，A 类。
