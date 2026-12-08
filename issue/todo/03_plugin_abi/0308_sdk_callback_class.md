# 0308 回调、资源方法与跨线程通道

目标包: embed, web0-plugin, web0-plugin-derive
目标文件: ./embed/plugin/callback.h, ./embed/plugin/callback.cc, ./crate/web0_plugin/src/function.rs, ./crate/web0_plugin/src/class.rs
前置依赖: 0304, 0306

## 一、闭环目标

页面把 JS 函数传给插件，插件能在 JS 线程同步调用或从后台线程安全投递调用；有状态资源以「不透明 GC 句柄 + 纯函数」作为主力形态，同时支持通过 `#[export] impl T` 为句柄挂载原型方法，且两种形态共用同一套对象槽、借用检查与 `v8::Private` 防环机制。

## 二、核心设计与规范要求

1. `JsFunction<'scope>` 是参数里收到的 JS 函数。`env.call(&f, this, args)` 经宿主调 `v8::Function::Call`，异常收进 `Result`。
2. 跨调用持有：`env.keep(&f)` 得到强句柄 `Js<JsFunction>`（0304），用前必须在它的 isolate 线程与上下文作用域里；若回调从属于某个不透明资源句柄，优先用 0304 的 `env.attach(&handle, key, &f)` 存进 JS 对象私有槽，避免跨语言循环引用。
3. 跨线程调用通道：`f.channel()` 返回 `Send + Sync` 的 `JsChannel`（对应 napi-rs 线程安全函数的简化版）。`call_async(args)` 往上下文所属线程投递异步调用任务，结果经 0306 的 future 返回；若仅发送通知（不关心返回值），提供非阻塞 `emit(args)`；上下文销毁后调用返回 `Err(Closed)`。宿主侧直接复用任务队列，不做复杂引用计数锁。
4. 双轨统一的资源对象模型（无 JS `class` 样板，契合 `./skill/js.md`）：
   - 首选「不透明句柄 + 纯函数」：工厂函数返回 `Own<T>`，模块内其他纯函数以 `&T` / `&mut T` / `Take<T>` 接收（0304），无需任何原型/方法绑定，直接兼容 ESM 按需解构和 V8 Fast API。
   - 可选「资源原型方法」：`#[web0_plugin::export] impl Conn { #[export] pub fn query(&mut self, sql: &str) -> ... }` 为 `Conn` 对应的 per-isolate `ObjectTemplate` 原型挂载方法（仅由 `Own<Conn>` 工厂函数返回实例，不暴露 JS `new Conn()` 构造函数）。方法调用与纯函数共用同一份内部字段拆包、`type_id` 校验与运行期防重入借用检查，以及同一套两阶段弱回调终结器（0304）。
5. 临时监听器函数：`env.create_function(closure)` 创建独立 JS 函数，支持按弱句柄随 GC 自动回收闭包。
6. 同一个对象的方法或纯函数并发重入 `&mut T` 时，运行期借用检查直接返回错误，绝不产生未定义行为。
7. 第一版不做 JS 继承、`class` 构造函数、`Symbol` 方法、迭代器协议与任意形式的属性描述符。

## 三、测试

- 调用 JS 函数：参数转换、返回值、抛异常各一例。
- 跨线程 `JsChannel`：`call_async` 与 `emit` 成功回到 JS 线程；上下文销毁后返回 `Err(Closed)`，不崩溃。
- `#[export] impl` 方法与纯函数混用操作同一个 `Own<Conn>` 句柄，验证共享同一套 `type_id`、`Take<Conn>` 释放后双方均报 `resource closed`、方法重入 `&mut self` 报错，10 万个实例 GC 后 drop 计数与外部内存归零。

## 四、相对参考路径

- `./engine/src/v8/include/v8-function.h:60`
- `./engine/src/v8/include/v8-template.h:586`
- `./engine/src/v8/include/v8-persistent-handle.h:149`
- `./engine/src/v8/include/v8-weak-callback-info.h:49`

## 五、验收标准与执行命令

- `cargo test -p web0-plugin -p web0-plugin-derive` 与宿主测试目标里上述用例全绿。
