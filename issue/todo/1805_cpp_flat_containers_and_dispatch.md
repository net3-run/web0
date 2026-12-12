# 1805 C++ 插件运行时热路径容器扁平化与零堆分配分发

目标包: `embed/plugin`, `embed/BUILD.gn`
目标文件: `embed/plugin/plugin_env.cc`, `embed/plugin/plugin_context.h`, `embed/plugin/plugin_context.cc`, `embed/plugin/handle.h`, `embed/plugin/buffer.h`, `embed/plugin/buffer.cc`, `embed/BUILD.gn`
前置依赖: 1707, 1802

## 一、闭环目标

优化 `embed/plugin` 热路径的时间复杂度与空间局部性：消灭 `KeyOf`/`PrivateOf` 与 `BufferTable` 的 $O(\log N)$/$O(N)$ 查找，消除每次 JS→Rust 调用中字符串参数的逐条 `make_unique` 分配与 `ClosureCall` 的参数数组堆分配。

## 二、核心设计与规范要求

1. **`KeyTable` 与 `KeyOf`/`PrivateOf` 降为 $O(1)$ 数组索引**
   - `PluginContext::key_li_` 是 `std::map<uint32_t, v8::Global<v8::String>>`，键 ID 是从 1 起稠密自增的 `uint32_t`；`PluginHandle::private_li_`（`handle.h`）同理。两者改为 `std::vector<v8::Global<v8::String>>`/`std::vector<v8::Global<v8::Private>>`，按 `id - 1` 直接索引。
   - `KeyTable`（`plugin_env.cc` 的匿名命名空间）用 `std::map<std::string_view, uint32_t>` 做驻留；键文本在 `KeyText(id)` 里加 `base::Lock` 并 `std::string` 拷贝。改为固定页表（`std::deque<std::array<char, 64 * 1024>>` + 原子已提交长度），字符串地址稳定，`KeyText` 返回 `std::string_view`，命中与未命中都不拷贝。
2. **`BufferTable` 借用与固定检测降为 $O(1)$**
   - `BufferTable::IsExclusive`/`IsPinned`/`AddPinStore`/`RemovePinStore` 现在对 `borrow_li_`/`pin_count_li_` 做 `std::any_of`/`std::find_if`，`RemovePinStore` 还会 `vector::erase` 搬移。
   - 改为一张 `absl::flat_hash_map<const void*, PinState>`（`{uint32_t pin_count; uint32_t exclusive_borrow_count}`）承担 `IsExclusive`/`IsPinned`/`AddPinStore`/`RemovePinStore`；`Borrow` 里那一圈 `for (const BorrowEvent& event : borrow_li_)` 的独占检查同样查这张表。借用回滚仍按插入序，保留 `std::vector<BorrowEvent>` 只做尾部 `resize(mark)`，不做 `erase`。`Borrow`/`Pin`/`Unpin` 均摊 $O(1)$。
3. **字符串参数走调用级 bump arena**
   - `SlotFromValue` 的 `WEB0_PL_TAG_STR` 分支每次 `std::make_unique<v8::String::Utf8Value>` 再 `text_li().push_back`，一次调用 N 个字符串参数就是 N 次 `new` + N 次析构；`ValueCall` 的 `thrown_message` 也是同一条路径。改为调用级 `TextArena`：`std::deque<std::array<char, 64 * 1024>>` 定长块，`Add(v8::String)` 用 `String::WriteUtf8V2` 直接写进当前块并返回 `std::string_view`；块地址在 `deque` 上稳定，`RetainFrame` 的 `text_li_` mark/resize 换成 arena 的 `used` mark/reset。两处 `make_unique<Utf8Value>` 一起换。
   - **不要**用函数栈上的 512 字节缓冲：`slot->u.str` 在 `SlotFromValue` 返回后仍被插件读取，栈帧已失效。
   - `ClosureCall` 的 `std::vector<web0_pl_slot_t> slot_li(argc)` 改为 `std::array<web0_pl_slot_t, WEB0_PL_MAX_ARGS>`，与 `ValueCall` 对齐；入口处加 `argc <= WEB0_PL_MAX_ARGS` 的同一个判断。
   - `CallerGet`/`CallTake` 的 `static thread_local base::NoDestructor<std::string>` 保持原样：`origin` 与 `message` 按 ABI 在调用返回后仍被借用，TLS + 容量复用是这里唯一正确且零额外分配的形状，不改成回调。
4. **`plugin_context.h` 的热路径容器**
   - `module_li_`、`resolver_li_`、`builtin_call_li_` 改 `absl::flat_hash_map`；`prepared_li_`、`failed_li_`、`builtin_event_li_`、`msg_sub_li_` 改 `absl::flat_hash_set`；`export_li_` 改 `std::array<std::vector<const BuiltinExport*>, kBuiltinModuleCount>`（`builtin.h` 补 `kBuiltinModuleCount`），索引 $O(1)$。

## 三、测试

- `embed/plugin/plugin_host_test.cc`：高频属性读写（`KeyOf`）、大批量 `Pin`/`Unpin`/`Borrow`（含同 buffer 重复 pin 与借用冲突回滚）、短（<16B）与长（>64KB，跨 arena 块）字符串参数混合调用。
- `ClosureCall` 在 0 参到 `WEB0_PL_MAX_ARGS` 边界与超界（`argc = WEB0_PL_MAX_ARGS + 1`）各一条。
- `embed/plugin/v8_test.cc` 与 `handle_test.cc` 全绿。

## 四、相对参考路径

- `./embed/plugin/plugin_env.cc`
- `./embed/plugin/plugin_context.h`
- `./embed/plugin/plugin_context.cc`
- `./embed/plugin/handle.h`
- `./embed/plugin/buffer.h`
- `./embed/plugin/buffer.cc`
- `./embed/plugin/builtin.h`
- `./embed/plugin/plugin_host_test.cc`

## 五、验收标准与执行命令

- `grep -n 'std::map\|std::set' embed/plugin/plugin_context.h embed/plugin/handle.h` 无输出；`grep -n 'std::any_of\|std::find_if' embed/plugin/buffer.cc` 无输出。
- `grep -c 'make_unique<v8::String::Utf8Value>' embed/plugin/plugin_env.cc` 为 0；`grep -n 'std::vector<web0_pl_slot_t> slot_li' embed/plugin/plugin_env.cc` 无输出。
- `embed/BUILD.gn` 的 `source_set("plugin_host")` 有 `//third_party/abseil-cpp`，`gn check` 通过。
- 命令：`bun script/build.js web0:web0_plugin_host_test web0:web0_plugin_v8_test` 后跑两个测试二进制、`bun script/build.js web0:web0`（客户端仍增量构建）、`./test.sh`。

### 甄别记录（2026-12-13）

- 分类 **A**：只动 `embed/plugin` 与 GN 依赖，本机 macOS 增量构建 + `web0_plugin_host_test`/`web0_plugin_v8_test` 可验证。
- 核验成立：`PluginContext::key_li_` 是 `std::map<uint32_t, v8::Global<v8::String>>`(`plugin_context.h:391`)、`PluginHandle::private_li_` 是 `std::map<uint32_t, v8::Global<v8::Private>>`(`handle.h:239`)；`KeyTable` 是 `std::map<std::string_view, uint32_t>`(`plugin_env.cc:69`)，`KeyText`(`:92`) 每次拷贝 `std::string`，`KeyOf`(`:248`) 每次查 map。
- 核验成立：`BufferTable::IsExclusive`/`IsPinned` 是 `std::any_of`，`AddPinStore`/`RemovePinStore` 是 `std::find_if` + `erase`(`buffer.cc:136-174`)。
- 核验成立：`SlotFromValue` 的 STR 分支是 `make_unique<Utf8Value>` + `text_li().push_back`(`plugin_env.cc:1901`)，`ClosureCall` 是 `std::vector<web0_pl_slot_t> slot_li(argc)`(`:535`)，`ValueCall` 已经是 `std::array`(`:1541`)。
- 核验成立：`plugin_context.h` 里 `module_li_`/`resolver_li_`/`builtin_call_li_` 是 `std::map`，`prepared_li_`/`failed_li_`/`builtin_event_li_`/`msg_sub_li_` 是 `std::set`，`export_li_` 是 `std::map<BuiltinModuleId, …>`(`:384-418`)。
- **删除**：审计把 `plugin_host.h` 的 `fn_at`/`obj_at`/`method_li`/`plugin_at_`/`obj_at_`/`loaded_path_li_` 与 `host_service.h` 的 `context_li_`/`call_li_`/`subscription_li_`/`close_li_`/`msg_li_` 列进本卡——这两张表在 `1904`（`plugin_host.cc` 注册表迁 Rust）与 `1903`（`host_service.cc` 5 张 `std::map` 迁 Rust）里整体删掉重写，本卡改它是白做。已从目标文件移除。
- **删除**：`delivery.h` 与 `async_task.h` 的 `std::map`/`std::set`（P17 1706/1707 的产物）归 `2401` 分片扁平化，本卡不碰，避免同文件两卡。
- 改写：审计说“调用栈上 512 字节栈缓冲处理短字符串参数”——`slot->u.str` 的生命周期跨过 `SlotFromValue` 的栈帧，栈缓冲会悬空；改为调用级 `deque` 块的 bump arena。
- 改写：审计说“清理 `plugin_env.cc` 的 `static thread_local base::NoDestructor<std::string>` 临时搬运槽”——`CallerGet` 的 `origin` 与 `CallTake` 的 `message` 按 ABI 在调用返回后仍被插件借用，TLS 复用容量就是最小正确形状，删掉反而要引入新 ABI，不做。
- 改写：审计说 `export_li_` “直接改为 `std::array<…, kBuiltinModuleCount>`”——`builtin.h` 的 `BuiltinModuleId` 只有 `kWindow`/`kApp` 两个值、没有 `kBuiltinModuleCount`，本卡顺带补这个常量，避免写死 2。
- 行号改符号：`plugin_env.cc:67-99`/`L250` → `KeyTable`/`KeyOf`；`buffer.cc:213-248` → `BufferTable::IsExclusive`/`IsPinned`/`AddPinStore`/`RemovePinStore`；`plugin_env.cc:1895-1906` → `SlotFromValue` 的 STR 分支；`plugin_env.cc:532` → `ClosureCall`；`plugin_context.h:377-411` → 该文件的表成员；`handle.h:265`/`268` → `private_li_`/`ctor_li_`。
- 文件重叠（先后）：本卡在 `1802`（删 18 个 `Window*` 包装与 `WEB0_PL_FIELD_END` 分支）之后、`1806`（`plugin_env.cc`/`plugin_context.cc` 拆文件）之前；`2402` 也改 `handle.h`/`buffer.cc`（`HandleSlot` 世代与 `buffer.cc` 的 pin 路径），必须在本卡的容器形状定稿之后，且只碰本卡没动的区域；`2302` 只改 `window_options.cc`，不冲突。
