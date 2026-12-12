# 1707 槽表与唤醒表统一

目标包: embed
目标文件: ./embed/plugin/slot_table.h, ./embed/plugin/wake_table.h, ./embed/plugin/wake_table.cc, ./embed/plugin/id.h, ./embed/plugin/handle.h, ./embed/plugin/handle.cc, ./embed/plugin/buffer.h, ./embed/plugin/buffer.cc, ./embed/plugin/async_task.h, ./embed/plugin/async_task.cc, ./embed/plugin/callback.h, ./embed/plugin/callback.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_context.cc, ./embed/plugin/host_service.h, ./embed/plugin/host_service.cc, ./embed/client/lifecycle.h, ./embed/client/lifecycle.cc, ./embed/client/host/runtime.cc, ./embed/plugin/plugin_host_test.cc, ./embed/plugin/handle_test.cc, ./embed/BUILD.gn
前置依赖: 1701, 1703, 1706

## 一、闭环目标

资源的代际槽表只有一份：handle 的 `vector<HandleSlot*>`+`free_li_` 与 buffer 的 `Entry{generation}`+`free_li` 合成 `plugin/slot_table.h`，token 仍是 `generation:44 | slot+1:20` 或 buffer 的 64 位 token，槽位复用、代际递增、清空语义一致。进程级唤醒表只有一份：async 的 `WakerRegistry`、channel 的 `Channels`、builtin 的 `WakeLi` 合成 `plugin/wake_table.h`；进程 id 只有 `AllocId(IdKind)` 一处，`NextProcessId`/`HostService::AllocId`/`AppEvents::kAppIdBase`/`Runtime::next_open_`/`next_plugin_load_` 全部删除。

## 二、核心设计与规范要求

1. `embed/plugin/slot_table.h`：模板 `SlotTable<T, uint32_t SlotBits>`，表项地址稳定（`std::unique_ptr<Entry>` 或 `std::vector<std::unique_ptr<Entry>>`），`Entry{generation, T value, bool live}`；`Add(T)` 复用 `free_li` 并把 generation 递增，`Get(token)`/`Find(token)` 校验代际，`Take(token)` 把值移出并释放槽位，`Clear()` 对每个 live 项执行 drop。`PluginHandle` 的 `slot_li_`/`free_li_` 改用它；`BufferTable` 的 `Table<T>::Entry`/`Acquire`/`Release`/`Find` 改用它。删除 `handle.h` 的 `NextGeneration`/`PackHandle` 之外的索引逻辑与 `buffer.h` 的重复 `Table` 结构；token 位宽常量留在 `slot_table.h`。
2. `embed/plugin/wake_table.h/.cc`：模板 `WakeTable<T>`，进程级 `base::Lock` + `std::map<uint64_t, T>`；`Register(id, T)`、`Find(id)`、`Take(id)`、`Wake(id, fn)`、`Clear()`。`T` 是 `FutureEntryRef`、`ChannelEntryRef` 或 `ContextWake`（原 `BuiltinWake`）。`AsyncTable` 的 `Wakers()`/`Find`/`Take` 与 `ChannelTable` 的 `Channels()`/`TakeChannel` 改用它；`PluginContext` 的 `RegisterBuiltinWake`/`UnregisterBuiltinWake`/`WakeLi` 改成 `WakeTable<ContextWake>`。`AsyncTable::Wake`/`ChannelTable::Wake` 仍各自做“一次在途”原子，但注册/查找/删除只走 wake table。
3. `embed/plugin/id.h`：`enum class IdKind : uint8_t { kCall, kSubscription, kMessage, kWaker, kChannel, kAppEvent, kAsk }`，`uint64_t AllocId(IdKind)` 把 kind 放在高 8 位、计数器放在低 56 位；`IdKindOf(id)` 供 `off`/`take` 快速拒绝。删除 `process_id.h` 的 `NextProcessId`、`HostService::AllocId`、`AppEvents::kAppIdBase`/`next_id_`、`Runtime::next_open_`/`next_plugin_load_`。`off` 的 id 空间从两套变一套，`app.off`/`window.off` 仍按 kind 拒绝不属于自己的 id，但不再依赖 2^52 分界。
4. `PluginContext` 的 `builtin_call_li_`/`builtin_event_li_`/`msg_sub_li_` 仍按 token/指针索引，但它们用 `AllocId(kCall/kSubscription/kMessage)`；`HostService::call_li_`/`subscription_li_`/`msg_li_`/`close_li_` 同样。`AppEvents` 的 `ask_li_`/`subscription_li_` 用同一分配器。`SDK` 的 `WindowId` 仍是窗口 id（i64），不是进程 token，本卡不改；SDK 的 handle 32+32 打包在 1708 检查。
5. `SlotTable` 的生命周期：`Take` 是唯一释放路径，`Clear` 只用于 context 关闭/表析构；`PluginHandle::Erase`/`ReleaseData`、`BufferTable::Release`、`AsyncTable::Close`、`ChannelTable::Close` 都改调 `SlotTable`/`WakeTable` 的接口，不再各自维护 `free_li`/`dropped` 标志。
6. 删除清单：`handle.h` 的 `slot_li_`/`free_li_` 原始容器与 `Erase` 里的手工释放；`buffer.h` 的 `Table<T>` 整套；`async_task.cc` 的 `WakerRegistry`；`callback.cc` 的 `ChannelRegistry`；`plugin_context.cc` 的 `WakeLi`/`WakeLock`；`process_id.h`；`HostService::AllocId`；`AppEvents::kAppIdBase` 与 `next_id_`；`Runtime` 的 `next_open_`/`next_plugin_load_`。`builtin.h` 的 grant 表已在 1704 移走，不在本卡。
7. 不改变 ABI：`web0_pl_*_t` 的 token/handle 宽度与语义不变；`SlotTable` 只换实现，不做“兼容旧 token”的额外分支。`AllocId` 的高 8 位 kind 是内部协议，不暴露给插件。

## 三、测试

- `handle_test`：槽位复用后代际不同；旧 handle 的 `Take`/`Borrow` 返回 `CLOSED`；`Clear` 对每个 live 项 drop 一次；20 位槽满时 `Add` 返回 0。
- `web0_plugin_host_test`：buffer 的 token 在复用后不串；async future 的 wake/settle/close 在 wake table 下行为不变；channel 的 id 查找/关闭；`off` 的 kind 拒绝；`AllocId` 不重复。
- `lifecycle_test`：`AppEvents` 的 ask/subscription id 与 `HostService` 不再需要 `kAppIdBase` 也能区分。
- 命令：`bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_client_test`、`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

## 四、相对参考路径

- `./embed/plugin/handle.h`
- `./embed/plugin/buffer.h`
- `./embed/plugin/async_task.cc`
- `./embed/plugin/callback.cc`
- `./engine/src/v8/include/v8-persistent-handle.h`
- `./engine/src/base/containers/span.h`

## 五、验收标准与执行命令

- `slot_table.h`/`wake_table.h`/`id.h` 建立；handle/buffer 共用槽表，async/channel/builtin 共用唤醒表，进程 id 共用 `AllocId(kind)`。
- `NextProcessId`、`HostService::AllocId`、`kAppIdBase`、`next_open_`、`next_plugin_load_` 删除；`WakerRegistry`/`ChannelRegistry`/`WakeLi` 删除。
- 槽位代际、wake/settle/close、id kind 拒绝的测试通过。
- 命令：`bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_client_test`、`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

### 甄别记录

- 核验成立：`handle.h` 有 `generation:44 | slot+1:20` 与 `free_li_`，`buffer.h` 有另一套 `Entry{generation}`/`free_li`/`Acquire`/`Release`；`async_task.cc` 有 `WakerRegistry`，`callback.cc` 有 `ChannelRegistry`，`plugin_context.cc` 有 `WakeLi`，三套都是 `id -> entry` 的进程表。
- 核验成立：id 五套：`process_id.h` 的 `NextProcessId`（waker/channel）、`HostService::AllocId`（call/sub/message）、`AppEvents::kAppIdBase`+`next_id_`、`Runtime::next_open_`、`Runtime::next_plugin_load_`；SDK 的 32+32 是窗口句柄打包，不在 C++ 进程 id 里。
- 改写：审计把“handle 的 generation+free list ↔ buffer 表”合到 slot_table，但 handle 的表项是稳定地址（V8 wrapper 存了 `HandleSlot*`），buffer 的槽位可以移动；本卡的 `SlotTable` 用 `unique_ptr` 保证地址稳定，buffer 也照此实现，不假设 `vector<T>` 可搬。
- 改写：审计说“builtin WakeLi ↔ AsyncTable ↔ ChannelLi ↔ SDK wake”统一。SDK 的 wake 是 `Env` 的 future waker（Rust 侧），不进程 id；本卡统一 C++ 的 `WakeLi`/`WakerRegistry`/`ChannelRegistry`，SDK 侧只做 1708 的映射检查。
