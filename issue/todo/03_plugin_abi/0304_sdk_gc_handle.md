# 0304 GC：句柄、终结器与上下文状态

目标包: embed, blink-plugin
目标文件: ./embed/plugin/handle.h, ./embed/plugin/handle.cc, ./crate/blink_plugin/src/handle.rs
前置依赖: 0303

## 一、闭环目标

Rust 侧持有的 JS 值有明确的寿命：要留住就换成句柄，由 V8 的 GC 决定何时失效并回调 Rust。Rust 的数据交给 JS 之后，GC 回收时自动调用 Rust 的 `Drop`。上下文销毁时逐个回收，不残留。

## 二、核心设计与规范要求

1. 强句柄 `Js<T>`：`env.keep(&value)` 让宿主建一个全局句柄，返回整数编号，表挂在 `PluginContext` 上。`Js<T>` 不实现 `Send`，drop 时若不在所属线程，编译期就拦住。
2. 弱句柄与终结：`env.weak(&object, data, finalize)` 用 `Global::SetWeak`。第一遍回调里只允许释放句柄，不能调任何 V8 API；真正的 `Drop` 放第二遍回调，第二遍禁止执行 JS。
3. `v8::External` 没有终结器，只有构造与取值，不能拿它承载 Rust 数据的寿命。
4. Rust 闭包变成 JS 函数：`env.create_function(closure)` 把闭包放进 `PluginContext` 的闭包槽，槽号写进函数模板的 `data`，返回的 JS 函数被弱句柄跟踪，GC 回收时 drop 闭包。这就是“注入的 Rust 函数可以被 GC”的运行期形态。按插件登记的函数随上下文销毁回收，运行期临时创建的随 GC 回收。
5. 对象上的 Rust 指针用带标签的内部字段存放，本版必须带 tag。取指针前核对槽上的类标签，防类型混淆。
6. 上下文销毁的顺序：先 drop 全部 future，再 drop 闭包槽与外部对象，最后释放全部句柄。这一步不经过 GC，保证导航之后不残留。
7. `FinalizationRegistry` 是 JS 侧的等价物，宿主不用它做回收，只在测试里验证对象确实被回收。
8. 终结回调在哪个线程调，头文件没有写明，按“GC 发生在 isolate 线程”处理，测试里断言线程。

## 三、测试

- 强句柄：keep 之后强制 GC，值仍可用；drop 之后弱回调被调恰好一次。
- 外部对象：创建 10 万个带 Rust 数据的 JS 对象且不持有引用，强制 GC 后 drop 计数等于创建数。
- 上下文销毁：导航 100 次后 drop 计数等于创建数，句柄表为空。
- 闭包函数：上下文销毁后闭包被 drop；运行期创建且不再被引用的闭包在 GC 后被 drop。

## 四、相对参考路径

- `./engine/src/v8/include/v8-persistent-handle.h:149`
- `./engine/src/v8/include/v8-weak-callback-info.h:49`
- `./engine/src/v8/include/v8-external.h:52`
- `./engine/src/v8/include/v8-object.h:618`
- `./engine/src/v8/include/v8-isolate.h:1358`

## 五、验收标准与执行命令

- `cargo test -p blink-plugin` 与宿主测试目标里上述用例全绿。
