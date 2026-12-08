# 0308 回调与对象：从 Rust 调 JS、类与事件

目标包: embed, blink-plugin, blink-plugin-derive
目标文件: ./embed/plugin/callback.h, ./embed/plugin/callback.cc, ./crate/blink_plugin/src/function.rs, ./crate/blink_plugin/src/class.rs
前置依赖: 0304, 0306

## 一、闭环目标

页面把 JS 函数传给插件，插件在 JS 线程上调用它。Rust 结构体包成 JS 对象，有构造函数、方法与终结器。别的线程也能安全地请求调用 JS。

## 二、核心设计与规范要求

1. `JsFunction<'scope>` 是参数里收到的 JS 函数。`env.call(&f, this, args)` 经宿主调 `v8::Function::Call`，异常收进 `Result`。
2. 跨调用持有：`env.keep(&f)` 得到 `JsFunction` 句柄（0304），用前要在它的 isolate 线程与上下文作用域里。
3. 跨线程：`f.channel()` 返回 `Send` 的句柄，`call_async(args)` 往上下文线程投任务执行调用，结果经 0306 的 future 回来。队列无界，上下文销毁后调用返回 `Err(Closed)`。这是 napi-rs 的线程安全函数的简化版，宿主侧就是任务队列，不做引用计数那一套。
4. 类：`#[blink_plugin::class] struct Conn` 生成构造函数模板（实例模板的内部字段数是 1）、方法与访问器。`new Conn(...)` 把 `Box<Conn>` 写进内部字段，带 tag。
5. 终结：每个实例配一个弱句柄，第二遍终结回调里 drop（0304 第 2 条）。取指针前核对类标签。
6. 构造函数里不要做阻塞初始化，惯例是写一个返回 Promise 的工厂函数。
7. 事件：`env.create_function(closure)` 创建监听器，页面可以保存它，配合句柄在之后调用。
8. 同一个对象的方法重入时，可变借用用运行期借用检查，重入返回错误而不是未定义行为。
9. 第一版不做继承、`Symbol` 方法、迭代器协议与任意形式的属性描述符。

## 三、测试

- 调用 JS 函数：参数转换、返回值、抛异常各一例。
- 跨线程调用成功；上下文销毁后返回 `Err(Closed)`，不崩溃。
- 10 万个实例被 GC 后 drop 计数正确；用伪造的对象调方法被拒绝。
- 方法重入返回错误。

## 四、相对参考路径

- `./engine/src/v8/include/v8-function.h:60`
- `./engine/src/v8/include/v8-template.h:586`
- `./engine/src/v8/include/v8-persistent-handle.h:149`
- `./engine/src/v8/include/v8-weak-callback-info.h:49`

## 五、验收标准与执行命令

- `cargo test -p blink-plugin -p blink-plugin-derive` 与宿主测试目标里上述用例全绿。
