# 0306 异步：Promise、JS 线程轮询与跨线程完成

目标包: embed, web0_plugin
目标文件: ./embed/plugin/async_task.h, ./embed/plugin/async_task.cc, ./crate/sdk/plugin/src/async_.rs, ./crate/sdk/plugin/src/task.rs
前置依赖: 0304, 0305

## 一、闭环目标

插件的 `async fn` 在 JS 侧返回 Promise。future 由宿主在 JS 线程上立即轮询并在挂起后驱动，插件不需要自带运行时；插件使用线程池、`qio` 或其他运行时干重活时，结果能安全回到 JS 线程；上下文销毁时未完成的任务立刻取消释放。

## 二、核心设计与规范要求

1. future 的 ABI 是 `{ data, poll(data, waker), drop(data) }`，`poll` 返回就绪或挂起，waker 是 `{ ctx, wake(ctx) }`。`wake` 可以从任意线程调。
2. 立即轮询一次：提交时先在当前调用内 poll，已完成的直接返回已解决或已拒绝的 Promise，省掉一次事件循环往返；挂起的进 `PluginContext` 的待完成表。
3. 唤醒：`wake` 往上下文所属线程的任务队列投一个任务，frame 是渲染线程，worker 是它自己的线程。任务里进入上下文作用域再 poll，完成后调 `Promise::Resolver`。同一上下文在队列未排空前的多次唤醒合并成单个任务，避免任务队列风暴。上下文所属线程有三种：frame 是渲染线程，worker 是它自己的线程，主脚本是它的宿主线程（1601）。
4. 跨线程：插件线程不碰 V8，只 `wake`。不用 `v8::Isolate::RequestInterrupt` 回传结果，它的注释要求回调不得重入。
5. 取消：上下文销毁时在 JS 线程上 drop 全部挂起的 future 并释放绑定的 `PinnedBuf`，之后迟到的 `wake` 不做事。Promise 被 GC 不触发取消，第一版不做。
6. 阻塞工作：`env.spawn_blocking(f)` 把闭包投到宿主线程池，返回可 `.await` 的任务，纯 CPU 与同步 I/O 任务不需要 tokio。插件要用 `qio`、`smol` 或 `tokio` 直接在 future 里用，SDK 不替它们绑死进程级运行时。
7. 异步函数的参数与寿命：借用缓冲用 0305 的 `PinnedBuf` 钉住 `BackingStore` 跨 `.await`；`Value<'scope>` 与 `Buf<'scope>` 不能跨 `.await` 持有，`'scope` 只在一次 poll 内有效，由 Rust 编译器拦住。跨 await 持有的 JS 值须先 `env.keep` 成强句柄 `Js<T>` 或传不透明资源句柄，await 之后在新的作用域里取回。
8. 异步函数一律走零分配参数槽慢路径（返回 `Promise` 对象，不适用 V8 161 Fast API，见 0307）。
9. 第一版不做 deno 的批量解析（多个结果一次 JS 调用）。它服务的是 deno 在 JS 侧维护的 Promise 表，我们直接调 `Resolver`，等 1202 的基准证明有瓶颈再优化。

## 三、测试

- 立即完成的 `async fn` 返回已解决的 Promise，事件循环零往返（任务计数断言）。
- 定时器之后完成的 future 正常解决与拒绝；10 万个挂起的 future 唤醒合并后，投递任务数远小于 future 数。
- 插件线程 sleep 后 `wake`，结果回到 JS 线程，断言线程。
- 导航后挂起的 future 被 drop，`PinnedBuf` 引用释放，计数正确，之后再 `wake` 不崩溃。
- `spawn_blocking` 的 CPU 任务不阻塞 JS 线程。

## 四、相对参考路径

- `./engine/src/v8/include/v8-promise.h:37`
- `./engine/src/v8/include/v8-isolate.h:1340`
- `./engine/src/third_party/blink/renderer/bindings/core/v8/script_promise_resolver.h:175`
- `./engine/src/third_party/blink/renderer/platform/scheduler/public/post_cross_thread_task.h:18`

## 五、验收标准与执行命令

- `cargo test -p web0_plugin` 与宿主测试目标里上述用例全绿。
