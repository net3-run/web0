# 2401 跨线程通道消除 O(N²) 队列擦除与全局锁、异步唤醒分片与投递表扁平化

目标包: `embed/plugin`
目标文件: `embed/plugin/callback.h`, `embed/plugin/callback.cc`, `embed/plugin/async_task.h`, `embed/plugin/async_task.cc`, `embed/plugin/wake_table.h`, `embed/plugin/delivery.h`
前置依赖: 1805

## 一、闭环目标

消除跨线程通道、异步唤醒表与高频窗口写入/事件投递的退化：

1. `callback.cc` 的 `PostChannel` 在锁下向 `ChannelEntry::task_li` 追加 `ChannelTaskRef`，`RunChannelTask` 调 `EraseQueuedLocked`（`std::remove_if` + 元素前移），突发 N 条消息退化为 O(N²)。
2. 1707 已把 `ChannelRegistry`/`WakerRegistry` 收成 `WakeTable<T>`，但每个实例仍是进程唯一 `base::Lock` + `std::map<uint64_t,T>`，`context`/`future`/`channel` 三类唤醒共三把全局锁；`RetiredChannelLi` 仍是全局 `std::vector`，`ChannelTable::Close()` 持锁线性扫描；`AsyncTable::id_li_` 是 `std::set<uint64_t>`。
3. `delivery.h` 的 `EventHub::entry_li_`、`AskTable::ask_li_`、`WriteQueue::write_li_` 都是 `std::map`，在 60–120Hz `MoveTo`/`SetBounds` 合并写入与事件广播上走红黑树。

## 二、核心设计与规范要求

1. **`ChannelEntry` 只留原子 `closed`，删除排队数组**
   - `PostChannel` 把 `ChannelTaskRef` 直接绑进 `runner->PostTask` 闭包，不再 `entry->task_li.push_back`；`ChannelEntry` 删除 `lock`/`task_li`。
   - 通道被 `DropChannel` 或 `ChannelTable::Close` 关闭时置 `closed = true`；已在队列的任务在 `RunChannelTask`/`~ChannelTask` 看到 `closed` 后单次 `Cancel()` 释放描述符。
   - 删除全局 `RetiredChannelLi`：非 Isolate 线程的 `DropChannel` 向 `entry->runner` 投递一次清理任务，在 Isolate 线程执行 `entry->fn.Reset()`；runner 已停摆时由上下文 `Close()` 统一回收，不另设全局链表。
2. **`WakeTable<T>` 分片扁平化**
   - `wake_table.h` 的 `entry_li_` 改 16 分片（`id & 15`），每片 `absl::flat_hash_map<uint64_t, T>` + `parking_lot::Mutex`；`Register`/`Find`/`Take`/`Wake`/`Clear` 只锁一片，`base::Lock` 删除。
   - `AsyncTable::id_li_` 由 `std::set<uint64_t>` 改 `absl::flat_hash_set<uint64_t>`。
3. **`delivery.h` 扁平化**
   - `EventHub::entry_li_`、`AskTable::ask_li_`、`WriteQueue::write_li_` 全部改 `absl::flat_hash_map`；`WriteQueue` 的 120Hz 合并写入只查一次表。

## 三、测试

- `embed/plugin/plugin_host_test.cc`：单通道突发 `emit` 10,000 条按序送达且无二次 `drop`；后台线程 `DropChannel` 与 `Close` 并发时 `v8::Global` 只在 Isolate 线程 `Reset`，未执行任务精确 `drop` 一次；多线程 `AsyncTable::Wake`/`Settle` 无丢唤醒/死锁。
- 计数断言：突发 10,000 条时 `EraseQueuedLocked`/`task_li` 不再存在（编译期即可确认）。

## 四、相对参考路径

- `embed/plugin/callback.h`
- `embed/plugin/callback.cc`
- `embed/plugin/async_task.h`
- `embed/plugin/async_task.cc`
- `embed/plugin/wake_table.h`
- `embed/plugin/delivery.h`

## 五、验收标准与执行命令

- `callback.cc` 无 `EraseQueuedLocked`/`task_li`/`RetiredChannelLi`；`ChannelEntry` 只有原子 `closed`。
- `wake_table.h` 是分片 `absl::flat_hash_map` + `parking_lot::Mutex`，无 `std::map`/`base::Lock`；`async_task.h` 无 `std::set`；`delivery.h` 无 `std::map`。
- 执行 `./test.sh`、`./sh/clippy.sh` 与 GN 目标 `web0_plugin_host_test`，均 0 失败。

### 甄别记录（2026-12-13）

分类 A（本机可做：`web0_plugin_host_test` 与 `./test.sh` 可验）。

- 前提核对：`callback.h` 的 `ChannelEntry` 仍有 `base::Lock lock; std::vector<ChannelTaskRef> task_li;`；`callback.cc` 仍有 `EraseQueuedLocked`（`std::remove_if` + `erase`）、`RunChannelTask` 里的 `EraseQueuedLocked`、`PostChannel` 的 `task_li.push_back`、`RetiredChannelLi`。**1707 已把 `ChannelRegistry`/`WakerRegistry` 换成 `wake_table.h` 的 `WakeTable<T>`**，但仍是 `base::Lock` + `std::map<uint64_t,T>`；`AsyncTable::id_li_` 仍是 `std::set<uint64_t>`；`delivery.h` 三张表仍是 `std::map`。
- 已修：把“`ChannelRegistry`/`WakerRegistry` 均用进程唯一 `base::Lock` 保护 `std::map`”改为 `WakeTable<T>` 三实例（`ChannelEntryRef`/`FutureEntryRef`/`ContextWakeRef`）；目标文件补 `wake_table.h`；“runner 停摆则挂上下文单链表”的兜底删掉，改为由 `Close()` 统一回收；行号改为 `PostChannel`/`EraseQueuedLocked`/`RunChannelTask`/`WakeTable::Register`/`AsyncTable::id_li_` 符号。
- 排序：1805 先做 `embed/plugin` 其它容器的 `absl` 化，本卡只改 `wake_table.h`/`callback.*`/`async_task.*`/`delivery.h`，不与 1805 同文件；1805 未归档不阻塞本卡，但两卡都用 `absl`，先 1805 可统一 include。
- 与 P24 其它卡重叠：2402 改 `handle.cc`/`buffer.cc`/`slot_table.h`，与 `wake_table.h` 是不同表；无同文件冲突。
- 结论：保留，A 类。
