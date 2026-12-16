# 0306 异步：Promise、JS 线程轮询与跨线程完成

目标包: embed, web0_plugin
目标文件: ./embed/include/web0_plugin.h, ./embed/plugin/async_task.h, ./embed/plugin/async_task.cc, ./embed/plugin/plugin_env.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_context.cc, ./embed/plugin/plugin_host.cc, ./embed/plugin/plugin_frame_observer.cc, ./embed/plugin/plugin_host_test.cc, ./embed/plugin/example/plugin.c, ./embed/client/renderer_client.cc, ./embed/BUILD.gn, ./crate/sdk/plugin/src/async_.rs, ./crate/sdk/plugin/src/task.rs, ./crate/sdk/plugin/src/buffer.rs, ./crate/sdk/plugin/src/env.rs, ./crate/sdk/plugin/src/entry.rs, ./crate/sdk/plugin/src/lib.rs, ./crate/sdk/plugin/tests/value.rs, ./crate/sdk/plugin_derive/src/sig.rs, ./crate/sdk/plugin_derive/src/export.rs, ./crate/sdk/plugin_sys/src/lib.rs, ./crate/sdk/plugin_sys/tests/layout.rs, ./crate/sdk/plugin_sys/tests/c/probe.c
前置依赖: 0304, 0305

## 一、闭环目标

插件的 `async fn` 在 JS 侧返回 Promise。future 由宿主在 JS 线程上立即轮询，挂起后由唤醒驱动；插件用线程池、`qio` 或其他运行时干重活时，结果安全回到 JS 线程；上下文销毁时未完成的任务立即取消释放。插件不用自带 async 运行时。

## 二、核心设计与规范要求

1. future 的 ABI：`web0_pl_future_t { abi_version, struct_size, data, poll, drop }`，`web0_pl_waker_t { ctx, wake }`，`web0_pl_future_poll_t`；`poll(env, data, waker, ret)` 返回 `WEB0_PL_OK`（就绪，`ret` 已填）、新增的 `WEB0_PL_PENDING=6`（挂起，`ret` 不动）或 `WEB0_PL_THROW`（异常挂在 `env` 上）。`drop(data)` 在 JS 线程上恰好调一次（就绪、拒绝或上下文销毁），释放整块插件分配；`drop` 不碰 V8、不调宿主，`poll` 从不释放它。ABI 升到 `0x00010005`，`web0_plugin_sys::Future/Waker/FuturePoll/PENDING`、`layout.rs`、`probe.c` 同步。

2. 立即轮询一次：`PluginContext::CallCallback` 在参数封送与状态检查之后，`ret_tag == WEB0_PL_TAG_FUTURE` 时要求 `ret.tag == TAG_FUTURE && ret.u.fut`，并检查 future 的 `abi_version/struct_size/poll/drop`；建 `v8::Promise::Resolver`（失败时先 `drop` 插件那块分配），把 future 记进 `AsyncTable`，在 `MicrotasksScope(kDoNotRunMicrotasks)` 里当场 poll；就绪 `Resolve`、异常 `Reject`、挂起返回 Promise。`Resolve`/`Reject` 的 `Maybe` 结果会被检查：调用路径上失败把 V8 的异常 `ReThrow` 给本次调用，唤醒路径上由 `TryCatch` 吞掉并记日志，不让异常逃出任务。Promise 在三种结果下都返回；入口本身仍可同步抛异常（不是 rejected promise）。

3. 唤醒：`ctx` 是进程全局的 64 位 id（不是指针，单调递增、永不复用）。`async_task.cc` 里的全局表 `id -> FutureEntry` 由 `base::Lock` 守护，`wake` 可来自任意线程。每个 entry 有 `posted`；任务里**先清 `posted` 再 poll**，poll 期间的唤醒最多再投一个任务。entry 用 `RefCountedThreadSafe`，排队任务持有引用，看到 `closed` 直接返回，不碰上下文。上下文自己的待完成 id 放在 `std::set` 里，settle 是 O(log N) 而不是线性扫描；`Add/Settle/Close` 有当前序列的 DCHECK，poll 任务有 isolate 当前线程的 DCHECK。

4. 任务线程：`PluginContext` 构造时收一个 `scoped_refptr<base::SequencedTaskRunner>`。frame（`plugin_frame_observer.cc`）与 worker（`renderer_client.cc`）取 `base::SequencedTaskRunner::GetCurrentDefault()`，并用 `HasCurrentDefault()` 守住；主脚本（1601）可以传 null，此时挂起的 future 以 `Error("the context has no task runner")` 拒绝。poll 与 `Close` 只在上下文的序列上跑，`wake` 只碰原子量与投递。

5. Promise 的寿命：`PluginContext` 的 `resolver_li_` 持强 `v8::Global<v8::Promise::Resolver>`，pending 的 Promise 不会被 GC 掉；页面丢弃 Promise 不取消任务，第一版取消只来自上下文销毁。

6. 上下文销毁：`Close` 在 `closed_ = true` 之后、`context_destroyed` 与句柄/字节表之前关闭异步表：摘掉 id、每个 future `drop` 一次、`Reset` 全部 resolver；排队中的 poll 任务持有 entry 引用，看到 `closed` 就返回。

7. 结果转换：poll 在宿主给的 HandleScope/Context::Scope 里跑，`ret` 的值字由宿主在 poll 返回后转成 JS 值；插件侧不开嵌套 HandleScope。唤醒任务在结算后用 `v8::MicrotasksScope(context, kRunMicrotasks)` 跑一次微任务，结算之后不再访问 `PluginContext`（微任务可能重入并关掉它）。

8. `spawn_blocking`：宿主表末尾追加 `spawn_blocking(env, desc)`，`web0_pl_blocking_desc_t { abi_version, struct_size, data, run, drop }`；先看 `struct_size` 再读 `run`。宿主用 `base::RefCountedThreadSafe` 的 `BlockingTask`（`async_task.h`）投 `base::ThreadPool` 的 `MayBlock` 任务：`run(data)` 之后 `drop(data)`；任务被关停跳过时由析构调 `drop`；`PostTask` 返回 false 时宿主保留本地引用并在调用线程 `DropNow()`，描述符随即清空，`dropped_` 保证恰好一次（泄漏的任务因此不会再 drop）。线程上没有 V8、没有 `env`、没有宿主调用。SDK 的 `task::spawn_blocking(f)` 返回 future：块只 `Box::into_raw` 一次，非 OK 才 `Box::from_raw` 收回；第一次 poll 调宿主，待结果时存一次 waker，工作线程写结果后唤醒一次；`f` 与结果 `Send + 'static`，panic 在 unwind 构建转 `Err`，future 被 drop 后置 `cancelled` 不再唤醒，Ready 之后不再返回 Pending。

9. 异步函数的参数：future 必须是 `'static`，`Env<'scope>`、`&T`、`Buf<'scope>`、`Value<'scope>` 不能跨 `.await`（编译期挡住）。跨 await 用 `Js<T>` 或 `PinnedBuf`；`PinnedBuf` 加了 `FromJs`（`TAG_VALUE` → `env.pin`）。`spawn_blocking` 的闭包不能带 `PinnedBuf`/`Js`/`Env`（`!Send`）。derive 接受 `async fn`，描述符 `ret_tag = TAG_FUTURE`，入口在参数转换后 `to_slot`/`to_slot_result` 装箱 future；`#[export(fast)]` 与 async 互斥。

10. 第一版不做 deno 的批量结算，直接调 `Resolver`；异步函数一律走零分配参数槽慢路径，不适用 V8 Fast API（0307）。

## 三、测试

- 假宿主（`crate/sdk/plugin/tests/value.rs`）扩展唤醒队列、`spawn_blocking`、future 表与异步导出：
  - 立即完成的 `async fn`：入口返回 `TAG_FUTURE`，第一次 poll 就 `OK`，唤醒为 0，`drop` 恰好 1；
  - `YieldOnce`：第一次 poll `PENDING` 并唤醒一次，poll waker 后第二次 poll `OK`，`drop` 恰好 1；
  - `Err(JsError)`：poll 返回 `THROW`，promise 以相应种类与消息拒绝；
  - 过期的 waker（future 已 drop）是空操作；
  - `PinnedBuf` 跨 await：完成后 pin 计数归零；上下文关闭时 future 被 drop、pin 由字节表的关闭释放且不再调 `buf_unpin`；
  - `spawn_blocking`：入口/poll 先返回，工作线程跑完经 waker 回到测试线程；future 先 drop 时不再唤醒；宿主拒绝投递（`ERR_ARG`）时闭包恰好 drop 一次、不建线程；
  - `panic`：poll 里 panic、以及返回值 `ToJs` 里 panic，都变成 promise 的 `Error`，块恰好 drop 一次；
  - `PENDING` 且 `env` 上有异常：按宿主规则拒绝并 drop；
  - 编译失败用例（`src/lib.rs` doctest）：`spawn_blocking` 闭包捕获 `PinnedBuf`/`Js`；异步函数跨 await 持有 `Buf<'_>`/`&str`；
  - 描述符：异步函数 `ret_tag == TAG_FUTURE`，参数标签与名字正确。
- 宿主测试（无 V8，`embed/plugin/plugin_host_test.cc`）：注册一个异步描述符并核对 tag/参数名；`base::TestSimpleTaskRunner` 上大量 wake 只投一个任务、关闭时全部记录被 drop、迟到 wake 无操作、关闭后排队任务不触达 poll、无 runner 的上下文可关闭；`BlockingTask` 未运行就被析构、运行后 drop、被池拒绝后 `DropNow` 三种路径都恰好 drop 一次。
- 真实 V8 的 Promise 结算/微任务顺序、`Resolve` 失败与终止、跨线程 sleep 后 wake 的线程断言、导航/GC 与真实 BackingStore pin、10 万 pending 的内存与投递数（含 O(log N) settle）：归 0309 的宿主测试与 bench。
- `./test.sh`、`./sh/clippy.sh`、`bun script/build.js web0:web0 web0:web0_plugin_host_test` 全绿，宿主测试 19 项通过。

## 四、相对参考路径

- `./engine/src/v8/include/v8-promise.h:37`（`Promise::Resolver`）
- `./engine/src/v8/include/v8-microtask-queue.h:138`（`MicrotasksScope`）
- `./engine/src/base/task/sequenced_task_runner.h:340`（`GetCurrentDefault`）
- `./engine/src/base/task/thread_pool.h:76`（`ThreadPool::PostTask`）
- `./engine/src/third_party/blink/renderer/bindings/core/v8/script_promise_resolver.cc:170`（结算时不跑微任务）

## 五、验收标准与执行命令

- ABI `0x00010005` 追加 `WEB0_PL_PENDING`、`web0_pl_future_t`、`web0_pl_waker_t`、blocking 描述与 `web0_pl_host_t.spawn_blocking`；`host_check`、`plugin_sys`、`layout.rs`、`probe.c` 同步。
- `cargo test -p web0_plugin -p web0_plugin_sys -p web0_plugin_derive`、`./test.sh`、`./sh/clippy.sh` 通过。
- `bun script/build.js web0:web0 web0:web0_plugin_host_test` 通过，宿主测试全绿。
