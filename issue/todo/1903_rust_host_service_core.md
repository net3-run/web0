# 1903 将 host_service.cc（1412 行）核心路由与状态机迁移至 Rust

目标包: `embed/rust/core`, `embed/plugin`, `crate/sdk/plugin_sys`, `embed/BUILD.gn`
目标文件: `embed/rust/core/src/host_service.rs`, `embed/plugin/host_service.h`, `embed/plugin/host_service.cc`, `embed/BUILD.gn`
前置依赖: 1706, 1707, 1802, 1902

## 一、闭环目标

`embed/plugin/host_service.cc` 是全仓最大的纯业务 C++ 单文件（1412 行），且完全不依赖 V8、Blink、Mojo 或 `//content`——其本质是一个跨 UI 线程、渲染线程与主脚本线程的进程内消息代理与异步调用路由状态机（管理上下文注册、窗口请求调用表、事件订阅、关窗确认与宿主消息预算）。本卡将其核心状态机与路由表整体迁入 `embed/rust/core/src/host_service.rs`，用 Rust 类型系统与 $O(1)$ 扁平表替代 5 张 `std::map` + 手工 `std::shared_ptr` 锁管理，将 `host_service.cc` 压薄至 ~150 行任务投递胶水。

## 二、核心设计与规范要求

1. **清晰的 C++/Rust 职责切分（零热路径性能损失）**
   - **Rust（`embed/rust/core/src/host_service.rs`）**：完全拥有所有状态表（`contexts`、`calls`、`subscriptions`、`close_requests`、`pending_messages`）与单调 ID/槽位分配，使用 `parking_lot::Mutex` + 紧凑 `HashMap`/槽位表实现 $O(1)$ 路由；锁内只做纯内存状态变更，返回需要派发的动作列表（在锁外执行回调，根除重入死锁）。
   - **C++（`embed/plugin/host_service.cc`）**：仅保留 `base::SequencedTaskRunner::PostTask` 的薄桥接（将 Rust 产出的派发回调投递到目标线程），不持有任何业务 `std::map` 或状态副本。
2. **复用 1802 统一后的 C ABI 结构体**
   - 直接复用 `web0_plugin_sys` 的 `WindowOp`、`Result`、`EventKind` 布局，Rust 侧零序列化/反序列化，跨边界直接传递定长 C 结构与借用切片。
3. **严禁防御式回退**
   - 已关闭上下文或无效调用 ID 直接返回 `ERR_CLOSED` / `ERR_NOT_FOUND`，删除 C++ 原实现中层层冗余的空指针兜底与旧版本字段兼容判断。

## 三、测试

- 在 `embed/rust/core` 中编写高并发多线程压力测试（模拟 UI 线程、多渲染上下文与主脚本同时注册/取消/发 `WindowOp`/推事件/关窗竞态），验证无死锁、无泄漏且锁外派发不重入。
- 运行 `embed/plugin/plugin_host_test.cc` 与客户端窗口/事件全量集成测试。

## 四、相对参考路径

- `embed/plugin/host_service.cc`
- `embed/plugin/host_service.h`
- `crate/sdk/plugin_sys/src/lib.rs`
- `embed/BUILD.gn`

## 五、验收标准与执行命令

- `embed/plugin/host_service.cc` 从 1412 行压减至 200 行以内，所有状态表与路由逻辑由 Rust 单一实现。
- 全部状态查表复杂度为均摊 $O(1)$，无 `std::map` 红黑树与锁内回调。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。
