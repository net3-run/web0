# 1805 C++ 插件运行时热路径容器扁平化与零堆分配分发

目标包: `embed/plugin`
目标文件: `embed/plugin/plugin_env.cc`, `embed/plugin/plugin_context.h`, `embed/plugin/plugin_context.cc`, `embed/plugin/handle.h`, `embed/plugin/handle.cc`, `embed/plugin/buffer.h`, `embed/plugin/buffer.cc`, `embed/plugin/plugin_host.h`, `embed/plugin/plugin_host.cc`, `embed/plugin/host_service.h`
前置依赖: 1707, 1802

## 一、闭环目标

全面优化 `embed/plugin` 热路径的时间复杂度与空间局部性：消灭遍布热路径的 `std::map`/`std::set` 红黑树与 $O(N)$ 线性扫描，并消除每次 JS↔Rust 调用中对字符串参数、闭包参数数组和 TLS 缓冲的无谓堆分配。

## 二、核心设计与规范要求

1. **`KeyTable` 与 `KeyOf` / `PrivateOf` 从 $O(\log N)$ 红黑树 + 加锁拷贝降为 $O(1)$ 无锁数组索引**
   - `embed/plugin/plugin_env.cc:67-99`（`KeyTable`）与 `L250`（`KeyOf`）：键 ID 是从 1 开始的稠密自增 `uint32_t`，当前 `PluginContext::key_li_` 用 `std::map<uint32_t, v8::Global<v8::String>>` 做红黑树查找，且每次 `KeyText(id)` 都要加全局 `base::Lock` 并拷贝 `std::string`。
   - 改为：`PluginContext::key_li_` 与 `PluginHandle::private_li_`（`handle.h:265`）统一改为 `std::vector<v8::Global<...>>` 按 `id - 1` 直接 $O(1)$ 索引；`KeyTable` 使用分块只追加表（如 `std::deque<std::string>` + 原子已提交长度或固定页表）保证字符串地址稳定，`KeyText(id)` 无锁返回 `std::string_view`，缓存未命中也零 `std::string` 拷贝。
2. **`BufferTable` 借用与固定检测从 $O(N)$ 线性扫描降为 $O(1)$**
   - `embed/plugin/buffer.cc:213-248`：`IsExclusive`、`IsPinned`、`AddPinStore`、`RemovePinStore` 当前对 `borrow_li_` 与 `pin_count_li_` 使用 `std::any_of` / `std::find_if` 做 $O(N)$ 线性扫描（且 `RemovePinStore` 对 `vector` 做 `erase` 搬移）。
   - 改为 `absl::flat_hash_map<const void*, PinState>`（合并 `pin_count` 与活跃借用计数，零线性扫描、零 `vector::erase`），单次 `Borrow`/`Pin`/`Unpin` 均为均摊 $O(1)$。
3. **热路径字符串与参数槽零堆分配**
   - `embed/plugin/plugin_env.cc:1895-1906`（`SlotFromValue`）：当前每个 `WEB0_PL_TAG_STR` 参数都执行 `std::make_unique<v8::String::Utf8Value>` 堆分配并 push 到 `text_li_`。改为调用栈上固定缓冲（如 512 字节栈缓冲配合 `v8::String::WriteUtf8V2`）处理绝大多数短字符串，仅当超长时落入调用级可复用 `std::vector<char>` arena，消除常规字符串参数的每次 `new`/`delete`。
   - `embed/plugin/plugin_env.cc:532`（`ClosureCall`）：将 `std::vector<web0_pl_slot_t> slot_li(argc)` 改为栈数组 `std::array<web0_pl_slot_t, WEB0_PL_MAX_ARGS>`（与 `ValueCall` L1531 对齐，零堆分配）。
   - 清理 `plugin_env.cc:1054,1456` 的 `static thread_local base::NoDestructor<std::string>` 临时搬运槽，改由调用方提供输出回调或固定生命周期视图。
4. **全量替换 `embed/plugin` 中的低效红黑树容器**
   - 将以下高频查表容器从 `std::map` / `std::set` 替换为 `absl::flat_hash_map` / `absl::flat_hash_set` 或定长数组（Chromium 内置，缓存行友好、无每节点堆分配）：
     - `plugin_context.h:377-411`：`module_li_`、`prepared_li_`、`failed_li_`、`resolver_li_`、`builtin_call_li_`、`builtin_event_li_`、`msg_sub_li_`；其中 `export_li_`（按 `BuiltinModuleId` 枚举索引）直接改为 `std::array<std::vector<const BuiltinExport*>, kBuiltinModuleCount>`，实现 $O(1)$ 索引。
     - `handle.h:268`：`ctor_li_` 改为 `absl::flat_hash_map<const void*, v8::Global<v8::Function>>`。
     - `plugin_host.h:48-53,126-131`：`fn_at`、`obj_at`、`method_li`、`plugin_at_`、`obj_at_`、`loaded_path_li_` 改为 `absl::flat_hash_map` / `absl::flat_hash_set`。
     - `host_service.h:502-510`：`context_li_`、`call_li_`、`subscription_li_`、`close_li_`、`msg_li_` 改为 `absl::flat_hash_map`。

## 三、测试

- 运行 `embed/plugin/plugin_host_test.cc` 与 `v8_test.cc`，补充高频属性读写（`KeyOf`）、大批量 `Pin`/`Unpin`/`Borrow` 并发冲突、超长（>512B）与短字符串参数混合调用的边界单测。
- 验证 `ClosureCall` 在 0 参到 `WEB0_PL_MAX_ARGS` 边界无越界。

## 四、相对参考路径

- `embed/plugin/plugin_env.cc`
- `embed/plugin/plugin_context.h`
- `embed/plugin/plugin_context.cc`
- `embed/plugin/handle.h`
- `embed/plugin/handle.cc`
- `embed/plugin/buffer.h`
- `embed/plugin/buffer.cc`
- `embed/plugin/plugin_host.h`
- `embed/plugin/plugin_host.cc`
- `embed/plugin/host_service.h`

## 五、验收标准与执行命令

- `embed/plugin/` 生产代码中零热路径 `std::map`/`std::set`（除有序遍历确有需求外），`KeyOf`/`PrivateOf`/`export_li_`/`BufferTable` 全部 $O(1)$。
- 短字符串参数与 `ClosureCall` 参数数组零堆分配。
- 执行 `./test.sh` 与对应 C++ 单测全绿。
