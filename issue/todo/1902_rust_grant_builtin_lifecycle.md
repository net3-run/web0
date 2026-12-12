# 1902 将 grant_table.cc、builtin.cc 与 lifecycle.cc 迁移至 Rust

目标包: `embed/rust/core`, `embed/plugin`, `embed/client`, `embed/BUILD.gn`
目标文件: `embed/rust/core/src/grant.rs`, `embed/rust/core/src/builtin.rs`, `embed/rust/core/src/lifecycle.rs`, `embed/plugin/grant_table.cc`, `embed/plugin/builtin.cc`, `embed/client/lifecycle.cc`, `embed/BUILD.gn`
前置依赖: 1706, 1801

## 一、闭环目标

`embed/plugin/grant_table.cc`（112 行）、`embed/plugin/builtin.cc`（277 行）与 `embed/client/lifecycle.cc`（234 行）三者均完全不依赖 V8、Blink 或 Chromium `//content`，属于纯能力位掩码表、内置模块导出词表与进程保活/询问状态机。本卡将三者整体迁入 `embed/rust/core`，直接复用 `cap` 位掩码类型，消灭 C++ `std::map` 红黑树 + `base::Lock` 与字符串能力比对，净删 ~600 行 C++。

## 二、核心设计与规范要求

1. **`grant_table.cc` → `embed/rust/core/src/grant.rs`**
   - 用 `parking_lot::RwLock<HashMap<(u64, u64), Grant>>` 替代 C++ 的 `base::Lock` + `std::map<std::pair<uint64_t, uint64_t>, Grant>`，读多写少场景实现无竞争 $O(1)$ 并发读取。
   - 暴露极简 C FFI（`web0_grant_set`、`web0_grant_remove`、`web0_grant_get`），直接读写 `u32`/`u64` 能力位掩码，不经字符串转换。
2. **`builtin.cc` → `embed/rust/core/src/builtin.rs`**
   - 将 `web0:window` / `web0:app` / `web0:host` 等内置模块的静态导出表直接迁入 Rust，导出项的权限字段直接绑定 `cap` 枚举位掩码（消除当前 C++ 中 `"win:create"` 等运行时字符串查表）。
   - 通过只读静态 C 切片接口向 `PluginContext::BindBuiltin` 提供过滤后的导出列表，编译期保证所有内置模块名与权限位合法一致。
3. **`lifecycle.cc` → `embed/rust/core/src/lifecycle.rs`**
   - 将 `KeepAlive` 位掩码（原子 `AtomicU32` 实现无锁增删）、`PendingAsk` 状态机与 1706 合并后的订阅/预算状态机迁入 Rust。
   - C++ 侧仅保留极薄的头文件内联封装或直接调用 `extern "C"` 导出符号，彻底删除旧 `.cc` 业务实现。

## 三、测试

- 在 `embed/rust/core` 中覆盖 `grant` 多线程并发读写、`builtin` 按 caller kind 与能力位掩码精确裁剪导出、`lifecycle` 保活计数归零与 `PendingAsk` 状态转移（防重复应答）单测。
- 运行 `embed/plugin` 与客户端全量测试，验证内置模块绑定与退出流程行为一致。

## 四、相对参考路径

- `embed/plugin/grant_table.cc`
- `embed/plugin/builtin.cc`
- `embed/client/lifecycle.cc`
- `embed/rust/cap/src/lib.rs`
- `embed/BUILD.gn`

## 五、验收标准与执行命令

- `grant_table.cc`、`builtin.cc`、`lifecycle.cc` 的核心逻辑全部由 `embed/rust/core` 提供，C++ 侧不再维护独立红黑树与字符串能力表。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。
