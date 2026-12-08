# 0304 GC：不透明句柄、私有槽防环与外部内存记账

目标包: embed, web0_plugin
目标文件: ./embed/plugin/handle.h, ./embed/plugin/handle.cc, ./crate/sdk/plugin/src/handle.rs
前置依赖: 0303

## 一、闭环目标

Rust 有状态对象与 V8 GC 深度融合、写起来像普通 Rust 函数：插件用 `Own<T>` / `&T` / `&mut T` / `Take<T>` 配合纯函数即可把状态交给 JS 管理，既支持 GC 自动 `Drop` 也支持显式释放提前归还 OS 资源；通过 `v8::Private` 私有槽把 Rust 句柄持有的 JS 回调存回 V8 堆内，彻底消除跨语言循环引用；所有大资源向 V8 报告外部内存压力，不滞后回收；上下文销毁时全部状态在 JS 线程按顺序立刻释放，零残留。

## 二、核心设计与规范要求

1. 不透明 GC 句柄（主力资源模型，`Resource` trait）：
   - 插件结构体实现或标注 `#[web0_plugin::resource]`（可选覆写 `fn external_size(&self) -> usize` 报告堆外或 OS 资源估值）。
   - 函数返回 `Own<T>` 时，宿主从 `PluginContext` 的紧凑句柄槽表分配槽位（含代际号、`type_id`、借用计数 `borrow_state` 与指向 `Box<T>` 的指针），创建带 1 个内部字段的 JS 包装对象，通过 `v8::Object::SetAlignedPointerInInternalField(0, slot_ptr, tag)` 写入（`./engine/src/v8/include/v8-object.h:618`），同时用 `v8::Global::SetWeak` 绑定两阶段弱回调。
   - 纯函数入参直接写 `&T`（共享借用）、`&mut T`（独占借用，运行期防重入检查，重入立即抛错拒绝而非 UB）或 `Take<T>`（显式消费：立刻把槽置为已移出状态、扣减外部内存记账并把 `T` 所有权还给 Rust 释放，适合窗口/文件/DB 连接等需要确定性立即释放的资源）。已 `Take` 释放的句柄若再被 JS 传入，抛 `TypeError("resource closed")`。
   - 不依赖 `v8::External`（它没有终结器，`./engine/src/v8/include/v8-external.h:52`），也不用接入 Blink `cppgc`/Oilpan，完全独立于 Blink。
2. 外部内存记账：`Own<T>` 包装与 `Take<T>`/终结释放时，若 `external_size() > 0`，通过宿主持有的 `v8::ExternalMemoryAccounter`（`./engine/src/v8/include/v8-external-memory-accounter.h:38`）准确调用 `Increase`/`Decrease`，触发 V8 及时启动 Minor/Major GC。
3. 两阶段终结保证线程安全：`Global::SetWeak` 第一遍回调只调用 `Reset()`（不碰任何 V8 API），并调用 `SetSecondPassCallback`（`./engine/src/v8/include/v8-weak-callback-info.h:53`）；第二遍回调在 JS isolate 线程上安全执行 `Drop` 并释放槽位（禁止在第二遍回调里执行 JS）。
4. 打破 JS↔Rust 循环引用（`v8::Private` 私有槽）：
   - 宿主提供 `env.attach(target_obj, private_key, js_val)` 与 `env.attached(target_obj, private_key)`，底层使用 `v8::Private::ForApi`（`./engine/src/v8/include/v8-object.h:49`）在 JS 包装对象上挂不可枚举、JS 代码无法枚举访问的隐藏槽。
   - 当不透明句柄需要绑定 JS 回调时（比如窗口句柄上的 `move`、`close` 事件，1303 的 `on(win, kind, cb)`），**Rust 侧不持有 `JsFunction` 强句柄**，而是把回调存到该句柄对应的 JS 对象私有槽里，Rust 只通过轻量 ID 触发读取并调用。这样「JS 句柄 -> 回调闭包 -> 捕获 JS 句柄」整条引用环完全留在 V8 堆内，V8 标记清除 GC 原生自动回收整个环，无需 Rust 实现 `Trace` 宏。
5. 跨调用 JS 值句柄：
   - 强句柄 `Js<T>`：`env.keep(&value)` 在 `PluginContext` 的 O(1) freelist 槽表建 `v8::Global<v8::Value>`，返回带代际校验的整数句柄；`Js<T>` 标记 `!Send`（编译期拦住跨线程误用），Rust 侧 `Drop` 时若上下文未销毁即归还槽位。
   - 弱句柄 `WeakJs<T>`：`env.weak_ref(&value)` 建弱全局句柄，用于观察对象是否仍存活而不阻止 GC。
6. 临时 Rust 闭包变成 JS 函数：`env.create_function(closure)` 把闭包放进 `PluginContext` 闭包槽，返回弱句柄跟踪的 JS 函数，GC 回收或上下文销毁时 drop 闭包。
7. 上下文销毁顺序（不经过 GC，导航后立即清理）：
   1. 标记上下文已关闭，drop 全部挂起的 future（0306）；
   2. drop 全部闭包槽；
   3. 遍历仍存活的不透明资源槽，执行 Rust `Drop` 并将 `ExternalMemoryAccounter` 归零；
   4. `Reset` 并清空全部强/弱 `Js<T>` 全局句柄表，清除 `PluginContext`。

## 三、测试

- 不透明资源：`Own<T>` 创建 10 万个带 1 KB 外部内存声明的对象且不留引用，验证 V8 及时触发 GC 且 `Drop` 计数与外部内存记账完全归零；测试 `&mut T` 重入报错；测试 `Take<T>` 立即释放后二次调用报 `TypeError`。
- 防循环引用测试：Rust 不透明句柄绑定引用自身 JS 变量的回调闭包（`h` 与 `cb` 互引），丢弃外层引用并强制 GC 后，验证 `h` 触发终结、`Drop` 执行且 `FinalizationRegistry` 收到通知。
- 强句柄：keep 之后强制 GC，值仍可用；drop 之后引用释放，弱句柄变空。
- 上下文销毁：导航 100 次后 `Drop` 计数等于创建数，全部槽表与 `ExternalMemoryAccounter` 归零。
- 终结线程断言：所有 `Drop` 回调的线程 ID 必须等于创建它的 isolate 线程 ID。

## 四、相对参考路径

- `./engine/src/v8/include/v8-persistent-handle.h:149`
- `./engine/src/v8/include/v8-weak-callback-info.h:49`
- `./engine/src/v8/include/v8-external.h:52`
- `./engine/src/v8/include/v8-object.h:49`
- `./engine/src/v8/include/v8-object.h:618`
- `./engine/src/v8/include/v8-external-memory-accounter.h:38`
- `./engine/src/v8/include/v8-isolate.h:1358`

## 五、验收标准与执行命令

- `cargo test -p web0_plugin` 与宿主测试目标里上述用例全绿。
