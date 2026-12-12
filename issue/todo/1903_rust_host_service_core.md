# 1903 将 host_service.cc 的状态表与路由迁移至 Rust（需重新设计）

目标包: `embed/rust/core`, `embed/plugin`, `crate/sdk/plugin_sys`, `embed/BUILD.gn`
目标文件: `embed/rust/core/src/host_service.rs`, `embed/plugin/host_service.h`, `embed/plugin/host_service.cc`, `embed/BUILD.gn`
前置依赖: 1706, 1707, 1802, 1902

## 一、闭环目标

`embed/plugin/host_service.cc` 现有 1368 行，是全仓最大的业务 C++ 单文件。它不依赖 V8、Blink、Mojo 或 `//content`，但深度依赖 `//base`：`base::SequencedTaskRunner`、`base::OnceClosure`、`base::TimeTicks`、`base::RefCountedThreadSafe`、`base::Lock`。

P17 已把它收口为 `ContextRecord`、`EventHub`、`DeliveryBudget`、`Cancel`/`TaskPlan` 等结构，状态表是 `context_li_`、`call_li_`、`close_li_`、`msg_li_`、`send_li_` 五张 `std::map`，订阅表在 `EventHub`。这些表的读写与 C++ 回调、任务 runner、budget ticket、事件合并和取消逻辑交织在一起。

本卡的目标不是把 1368 行“搬过去”，而是先把边界重新设计成：Rust 拥有纯状态与路由决策，C++ 拥有线程投递、回调数据生命周期与 ABI 结构。没有这一步设计，迁移不成立。

## 二、核心设计与规范要求

1. **先定义跨语言契约，再谈迁移**
   - Rust 侧只能接收 POD 与借用切片，返回「需要 C++ 执行的动作列表」（投递任务、触发 waker、丢弃回调、应答 ask），不返回闭包、`std::function` 或 `shared_ptr`。
   - C++ 侧继续拥有 `base::SequencedTaskRunner`、`HostUi*`、`web0_pl_waker_t`、`HostEventCallback`、`DeliveryBudget::Ticket`。Rust 不持有任何 C++ 对象生命周期。
   - `HostResult`、`WindowOp`、`ContextRecord` 等跨边界前必须是定长、`repr(C)`、无指针字段的投影；`plugin_sys` 的现有结构含函数指针与 `*const c_void`，不能直接按值跨语言复制。

2. **状态表**
   - `context`、`call`、`close`、`msg`、`send` 五张表迁 Rust 后，ID/槽位分配、`BeginLocked`/`AddCallLocked`/`PostCallLocked` 的判定、`CancelLocked` 的收集都应在一次 FFI 调用内完成，返回动作列表。禁止每次 `StartOp`/`TakeCall` 都跨 FFI 多次往返。
   - 锁内只做纯内存变更；锁外由 C++ 执行动作。重入、`PostTask` 失败、runner 为空、budget 满等分支仍由 C++ 适配层处理。

3. **不承诺固定行数**
   - C++ 适配层仍要保留 ABI 结构校验、`HostResult` 拷贝、waker 触发、取消与 drop、事件合并、`DeliveryBudget` 记账。原卡“压薄至约 150 行任务投递胶水”不成立；目标应是“C++ 不再持有业务状态表”，行数由契约设计决定。

4. **错误与回退**
   - 已关闭上下文、无效调用 ID 直接返回 `ERR_CLOSED`/`ERR_NOT_FOUND`；不保留旧字段兼容探测与空指针兜底。

## 三、测试

- Rust 单测覆盖五张表的增删查、ID 分配不复用、取消竞态、消息预算与 send 预算的进出、同 context 多订阅的合并/顺序投递决策。
- 多线程压力测试模拟 UI 线程、多个渲染上下文与主脚本同时注册/取消/`StartOp`/推事件/关窗，验证无死锁、无泄漏、锁外动作不重入。
- C++ 侧运行 `web0_plugin_host_test` 与客户端窗口/事件集成测试，确认投递顺序与回调次数不变。

## 四、相对参考路径

- `embed/plugin/host_service.cc`
- `embed/plugin/host_service.h`
- `embed/plugin/delivery.h`（`EventHub`、`DeliveryBudget`、`ContextRecord`）
- `crate/sdk/plugin_sys/src/lib.rs`
- `embed/BUILD.gn`

## 五、验收标准与执行命令

- 在契约设计完成前不开始编码；验收标准随设计确定，至少满足：C++ 不再持有五张业务 `std::map`，Rust 侧无 C++ 对象生命周期，热路径无逐操作多次 FFI。
- `./script/build.js web0_plugin_host_test web0_host_test` 后运行对应 C++ 测试；`cargo test -p web0_core` 覆盖 Rust 单测。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。

### 甄别记录（2026-12-13）

- **核实**：`host_service.cc` 实为 1368 行（原卡写 1412）；五张 `std::map` 属实，订阅表已由 P17 的 `EventHub` 承担。文件不依赖 V8/Blink/Mojo/`//content`，但依赖 `//base` 的 `SequencedTaskRunner`、`OnceClosure`、`TimeTicks`、`RefCountedThreadSafe`，以及 `delivery.h` 的模板 `EventHub`、`DeliveryBudget`、`EventSink`。
- **核实**：P17 之后取消路径返回 `Cancel`（waker、ask 决定、drop 回调、UI call），投递路径返回 `TaskPlan`；这些都不是纯数据，Rust 无法原样拥有。`HostService::StartOp`/`TakeCall` 在每次插件窗口调用上，逐操作跨 FFI 会直接进入热路径。
- **结论**：原卡“Rust 完全拥有所有状态表，C++ 只剩 150 行 PostTask 胶水”在现有架构下不成立。要么保留 C++ 状态机（P17 刚完成的形态），要么先做一次跨语言契约重构，把动作列表与回调所有权定清楚；后者成本远高于本卡描述，且会与 1802 的 ABI 收口冲突。
- **分类 C（建议删除或重写）**：不建议按现卡开发。若保留，先产出契约设计与行数/性能预算，再重新拆分卡片；在此之前不要认领。
- **修订**：1412→1368；删除“150 行胶水”“C++ 仅 PostTask”“零热路径 FFI 损耗”等不成立表述；行号引用改为符号名；验收改为契约先行。
- **依赖**：1706/1707 已归档；1802 仍是 `todo`，1902 本卡建议删除，1903 的依赖链实际不成立。
