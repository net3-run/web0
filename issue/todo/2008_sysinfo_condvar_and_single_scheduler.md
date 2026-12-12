# 2008 清除 sysinfo 250ms 分片 sleep 轮询与盲睡等待，改为 Condvar 单调度线程

目标包: `app/sysinfo`
目标文件: `app/sysinfo/src/bind.rs`, `app/sysinfo/src/sampler.rs`
前置依赖: 1807

## 一、闭环目标

`app/sysinfo/src/bind.rs`（参考应用插件）存在三处典型的并发与轮询反模式：
1. `sleep_until`（L645–664）将定时等待切成 250ms 的 `thread::sleep` 碎片循环轮询 `stop: AtomicBool`，造成无效唤醒且 `unwatch` 最坏延迟 250ms。
2. `watch_fail`（L669–685）在推送错误后盲目 `thread::sleep(250ms)`（`WATCH_REPORT_GRACE`）赌页面线程已经消费掉消息再释放 `JsChannel`。
3. `watch_start`（L740–778）每注册一个 `watch` 就新建一条独立 OS 线程。

本卡彻底消除所有 `thread::sleep` 轮询与盲睡猜测，改为 `parking_lot::Condvar::wait_until` 驱动的单共享调度线程 + 显式投递确认。

## 二、核心设计与规范要求

1. **单共享调度线程 + 最小堆 + `Condvar::wait_until`（零分片轮询）**
   - 将多条 per-watch OS 线程收口为 1 条惰性启动的共享调度线程，内部维护按 `next_deadline` 排序的最小堆（`BinaryHeap<Reverse<...>>`）与 `parking_lot::Mutex` + `parking_lot::Condvar`。
   - 空闲时 `Condvar::wait` 彻底休眠（0% CPU）；有任务时 `Condvar::wait_until(earliest_deadline)` 精准睡到下一个触发点；`watch()` / `unwatch()` 修改堆后调用 `condvar.notify_one()` 实现 **0ms 瞬时响应**，彻底删除 `WATCH_SLEEP_MAX = 250ms` 与 `sleep_until` 分片轮询。
2. **消除 `WATCH_REPORT_GRACE = 250ms` 盲睡**
   - `watch_fail` 改用等待 JS 通道完成回调（如 `channel.call_async(...)` 或带完成确认的推送原语）来确定错误消息已投递到页面线程后再释放通道，删除 250ms 盲目 `thread::sleep`。
3. **测试同步去 `thread::sleep` 脆弱等待**
   - 清理 `app/sysinfo/tests/bind.rs` 中多余的 `thread::sleep(10ms)` 轮询断言，改用 `Condvar`/通道通知同步，提升测试确定性与执行速度。

## 三、测试

- 单元测试覆盖多路不同周期（如 200ms / 500ms / 2000ms）`watch` 共用单调度线程的准时触发、长周期 `watch` 调用 `unwatch` 后 <5ms 即刻停止、以及异常路径错误准确送达页面且无 250ms 阻塞。
- 静态检查确认 `app/sysinfo/src/bind.rs` 中零 `thread::sleep` 调用。

## 四、相对参考路径

- `app/sysinfo/src/bind.rs`
- `app/sysinfo/src/sampler.rs`
- `app/sysinfo/tests/bind.rs`

## 五、验收标准与执行命令

- `app/sysinfo/src/bind.rs` 删除 `WATCH_SLEEP_MAX`、`WATCH_REPORT_GRACE` 与全部 `thread::sleep`。
- 任意数量活跃 `watch` 仅占用 1 条后台调度线程，`unwatch` 零轮询延迟即时唤醒。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。
