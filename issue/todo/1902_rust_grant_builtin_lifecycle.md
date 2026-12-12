# 1902 将 grant_table.cc 迁至 Rust（builtin 与 lifecycle 保留 C++）

目标包: `embed/rust/core`, `embed/plugin`, `embed/BUILD.gn`
目标文件: `embed/rust/core/src/grant.rs`, `embed/plugin/grant_table.cc`, `embed/plugin/grant_table.h`, `embed/BUILD.gn`
前置依赖: 1801

## 一、闭环目标

三处代码的可迁移性并不相同，本卡只保留真正可迁的一处：

- `embed/plugin/grant_table.cc`（112 行）是纯 `std::map` 状态表：窗口 grant 的发布、清除、按 token 查询与按 origin 查询，无 V8/Blink/`//content` 依赖。
- `embed/plugin/builtin.cc`（277 行）已经是 `constexpr` 导出表，`ConstantsMatchExports` 在编译期用 `static_assert` 校验；`BuiltinExport::CapBit` 在首次裁剪时通过 Rust `web0_cap_of_name` 解析并原子缓存，运行时没有逐次字符串查表。迁到 Rust 不会减少热路径工作。
- `embed/client/lifecycle.cc`（209 行）在 P17 之后主要是 `AppEvents`：`EventHub`、`EventSink`/`AppEventCallback` 函数指针、`base::SequencedTaskRunner`、`base::OnceClosure`、超时 ask 表。`KeepAlive` 只有头文件内联的 `Add`/`Release`/`Any`。它不是纯状态机。

因此本卡把 grant 表迁入 `embed/rust/core/src/grant.rs`，`builtin.cc` 与 `lifecycle.cc` 保持 C++。

## 二、核心设计与规范要求

1. **grant 表（`grant.rs`）**
   - 键是 `(u64, u64)` 的 frame token，值是 `Grant { window_id: i64, cap: u32, origin: Box<str> }`。读多写少，用 `parking_lot::RwLock<HashMap<...>>` 或 `std::sync::RwLock`；GN 侧若用 `parking_lot`，依赖必须写 `//third_party/rust/parking_lot/v0_12:lib`，cargo 侧按规范 `cargo add parking_lot`。
   - FFI 只传 `u64`/`i64`/`u32` 与 `Text`（origin），不传 `std::string`。`GrantOfToken`/`GrantWindowOfToken`/`GrantOfOrigin` 用「返回值 + 是否命中」或 `-1` 哨兵，调用方不分配。
   - `GrantOfOrigin` 当前是 O(N) 全表扫描，并在同 origin 出现不同 `(window_id, cap)` 时返回无值。N 是窗口数（通常个位数），不要为它引入第二张索引表；如果引入，必须保持「一个 origin 只能有一个 window/grant，否则视为无值」的语义。
   - `GrantClearWindow` 用 `retain` 单趟完成；`GrantReset` 清空。锁内只改表，不回调、不分配外部对象。

2. **FFI 与 C++ 薄封装**
   - 导出 `web0_grant_publish`、`web0_grant_clear`、`web0_grant_clear_window`、`web0_grant_reset`、`web0_grant_of_token`、`web0_grant_window_of_token`、`web0_grant_of_origin`，签名与 `grant_table.h` 一一对应。
   - `grant_table.cc` 缩减为转发与 `std::optional` 组装；`grant_table.h` 的调用方不变。

3. **不迁移的部分**
   - `builtin.cc` 的静态表、`IsExportIdentifier`、`CropBuiltin`、`BuiltinSource` 保持 C++；能力位继续由 `cap` crate 解析并缓存。
   - `lifecycle.cc` 的 `AppEvents`、`AskTable`、`KeepAlive` 保持 C++；回调数据与线程投递不跨语言。

## 三、测试

- Rust 单测：同一 token 覆盖发布、token 查询、window 查询、按窗口清除、按 origin 查询；两个窗口同 origin 且 grant 不同返回无值；同 origin 同 grant 返回该值；清空后全部无值。
- 并发单测：多线程读与单线程写交替，读到的 grant 与它对应的 window 始终一致。
- C++ 侧运行 `web0_plugin_host_test` 与 `web0_host_test`，确认 renderer 的 grant 查询行为不变。

## 四、相对参考路径

- `embed/plugin/grant_table.cc`
- `embed/plugin/grant_table.h`
- `embed/rust/cap/src/ffi.rs`（Text 与 FFI 形状）
- `embed/BUILD.gn`

## 五、验收标准与执行命令

- `grant_table.cc` 不再持有 `std::map` 与 `base::Lock`，只剩 FFI 转发与 `std::optional` 组装。
- `builtin.cc`、`lifecycle.cc` 不因本卡改动。
- `cargo test -p web0_core` 覆盖 grant 单测；`./script/build.js web0_plugin_host_test web0_host_test` 后运行对应测试。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。

### 甄别记录（2026-12-13）

- **核实**：`grant_table.cc` 112 行，确为纯状态表；`builtin.cc` 277 行，导出表全是 `constexpr`，`static_assert(ConstantsMatchExports())` 在编译期校验；`builtin.h` 的 `BuiltinExport::CapBit` 已通过 `CapOfName`（Rust `web0_cap_of_name`）首次解析并存入 `std::atomic<uint32_t>`，不是每次运行时字符串查表。`web0:host` 不是内置模块：`kBuiltinModuleLi` 只有 `window` 与 `app`，`kHost` 是 `CallerKind`。
- **核实**：`lifecycle.cc` 实为 209 行（原卡写 234），P17 后主体是 `AppEvents` 的 `EventHub`、函数指针回调、`SequencedTaskRunner` 与 `OnceClosure` 投递；`KeepAlive` 只有头文件内联的三个方法。原卡“三者均纯状态机”“1706 合并后的订阅/预算状态机整体迁入”不成立。
- **核实**：grant 查询位于 `PluginContext::BuiltinGrant` 的安全判定路径，每次 `BuiltinGrant`/install 都会调用；跨 FFI 只为查一个通常不到十项的表，收益为负。`std::map` 在该规模下不构成瓶颈。
- **分类 C（建议删除）**：只有 grant 表可迁，但迁移动机不足；builtin 已在编译期与缓存上做尽，lifecycle 被 C++ 回调/任务投递绑住。保留整卡会把“纯状态机”这个不成立的前提带进开发。若一定要保留，只做 `grant.rs`，并把本卡视为可选清理而非性能项。
- **修订**：删除 `web0:host`、三文件纯状态机、净删约 600 行、消除运行时字符串查表等不成立条目；行号引用改为符号名；明确 builtin/lifecycle 不迁。
- **依赖**：1801 仍是 `todo`；`embed/rust/core` 不存在。
