# 1601 主脚本运行时：宿主线程与 isolate

目标包: embed
目标文件: ./embed/client/host/host_thread.h, ./embed/client/host/host_thread.cc, ./embed/client/host/runtime.h, ./embed/client/host/runtime.cc, ./embed/client/host/module_loader.h, ./embed/client/host/module_loader.cc, ./embed/client/host/prewarm.h, ./embed/client/host/prewarm.cc, ./embed/client/browser_main_parts.cc, ./embed/client/browser_main_parts.h, ./embed/client/config.h, ./embed/client/config.cc, ./embed/BUILD.gn, ./patch/rule/contentGn.js
前置依赖: 0202, 0205

## 一、闭环目标

主脚本跑在一条自己的线程与一个不依赖 Blink 的 isolate 上：能静态与动态导入 `app://` 下的 ES 模块，能用顶层 await、定时器、微任务与 `console`。应用逻辑不占 UI 线程，也不与任何窗口的页面 JS 共用线程。渲染器预热、并且 V8 真的初始化之后才建 isolate，退出时先于 content 的关闭步骤释放。

## 二、核心设计与规范要求

1. 线程与归属：`base::Thread`（默认消息泵）承载主脚本，线程名 `Web0Host`。isolate 的创建、进入、运行与销毁都只在这条线程上；UI 线程只持有它的任务队列与一个停止开关。其余线程不碰这个 isolate；唯一的例外是停止时的一次 `TerminateExecution`，见第 7 条。
2. isolate 不走 Blink：用 `gin::IsolateHolder`，类型 `IsolateType::kUtility`（`./engine/src/gin/public/isolate_holder.h:68`）。构造时显式传 `AccessMode::kSingleThread` 与 `AllowAtomicsWaitMode::kDisallowAtomicsWait`。上下文用 `v8::Context::New`，策略 `kAuto`。从 C++ 里接 `Then` 的入口 Promise 没有 JS 调用栈可以退，入口跑完后要显式 `PerformMicrotaskCheckpoint()` 一次，否则同步入口的完成回调永远不跑。
3. 必须先预热渲染器。`gin::V8Initializer::Initialize` 是进程级的一次性守卫（`./engine/src/gin/v8_initializer.cc:563`），单进程下由渲染线程上的 Blink 调它，而渲染线程要到第一个 `RenderProcessHostImpl` 启动时才创建。做法是在 UI 线程上建一个 `SiteInstance`，用 `SiteInstanceImpl::GetOrCreateProcess`（`ProcessAllocationSource::kEmbedder`）建出进程内 host，再显式调 `Init()` 启动，用 `RenderProcessHost::AddObserver` 等 `RenderProcessReady`。**`RenderProcessReady` 不等于 V8 可用**：2026-12-10 实测在它之后立刻建 `kUtility` isolate 会间歇 SIGTRAP。预热因此继续每 5 毫秒看 `gin::IsolateHolder::Initialized()`，为真才回调起宿主线程。`Prewarm` 从构造起有 10 秒的截止时间；到点还没有渲染器或 V8，就置失败并回调，客户端以非 0 退出，不会无窗口空转。回调一律投到 UI 线程，不在 `Prewarm` 构造里同步跑（那时持有它的 `prewarm_` 还没赋值）。`SiteInstance` 由客户端一直持有到应用结束，之后的窗口都复用这一个进程。
   `SiteInstanceImpl` 是 `//content` 的内部类，`gn check` 要求可见性；`patch/rule/contentGn.js` 的 `content_browser_visibility` 把 `//web0/*` 加进 `content/browser:browser` 的 visibility，客户端因此可以直接依赖 `//content/browser`。公开的 `GetOrCreateProcessForTesting` 带 `CHECK_IS_TEST()`，在正式构建里会中止，不能用。
4. 入口是 `app://localhost/` 的 ES 模块（`.js`/`.mjs`），由 `Config.start_script` 认出；`Config.start_li` 为空，客户端不起窗口。入口没有 `start` 是脚本却 `app` 没有目录，或脚本不在 `app://localhost`，都是配置错误。
5. 运行时的全局只有这几样，其余都由插件给：
   - `console.log`、`console.info`、`console.warn`、`console.error`：写成 `host: <一行>`。`--test` 时进标准输出，否则进客户端日志；不引入 `gin::Console` 是因为要把前缀与日志级别分开。
   - `setTimeout`、`setInterval`、`clearTimeout`、`clearInterval`：`base::OneShotTimer` / `base::RepeatingTimer` 排在宿主线程上，回调包 `TryCatch`；`setInterval` 的 0 毫秒按 1 毫秒算，免得空转。额外参数按 JS 的方式传给回调。
   - `queueMicrotask`：`Context::GetMicrotaskQueue()->EnqueueMicrotask`。
   - `import.meta.url`：`SetHostInitializeImportMetaObjectCallback`，值是模块的 URL。
   - 动态 `import()`：`SetHostImportModuleDynamicallyCallback`，解析后返回一个以模块命名空间兑现的 Promise，不是求值的完成值。对正在求值的模块（`kEvaluating`/`kInstantiating`）不再调 `InstantiateModule`/`Evaluate`，V8 对这些状态会 FATAL；改为拒绝一个明确的 `Error`。已求值的模块直接给命名空间，已实例化的模块只求值。

   没有 DOM、`fetch` 与 `TextEncoder`，主脚本要联网或编码时用插件。
6. 模块加载器只认 `app://localhost`，读文件走 0205 的 `Site::Read`，路径安全、符号链接逃逸与目录规则都不抄第二份。相对说明符按引用者的 URL 解析；按 URL 缓存已编译的 `v8::Module`，循环依赖交给 V8。静态导入走 `InstantiateModule` 的解析回调，求值走 `Evaluate`。`web0:<模块>` 由 1603 接管，其余 scheme 一律抛 `Error`。
7. 入口的求值 Promise 被拒绝（顶层抛错，或顶层 await 拒绝）时：记一条错误，退出码 1。退出码在 `PostMainMessageLoopRun` 收尾、宿主线程停掉之后用 `base::Process::TerminateCurrentProcessImmediately(1)` 落下；此时再往 `//content` 的关停里走没有意义。入口跑完之后才发生的未捕获异常与未处理的拒绝还没有接日志，与 1603 的 `error` 事件一起做；现在它们不改变运行状态。
8. 停止顺序：UI 线程先对 isolate 调一次 `TerminateExecution()`（`./engine/src/v8/include/v8-isolate.h:1304`，任何线程都能调），再向宿主线程投一个停止任务。停止请求另有一个原子标记：`Terminate()` 先置位再取 isolate，`Start()` 建好 isolate 后若已置位就自己终止，避免停止赶在 isolate 发布之前。`Stop()` 先 `CancelTerminateExecution()`，否则清 Global 与上下文时还处在 terminating 状态；入口被终止时不跑 `PerformMicrotaskCheckpoint`。宿主线程清掉定时器、释放模块缓存与上下文，然后发完成信号。UI 线程用 `base::WaitableEvent::TimedWait` 等 2 秒；事件是 `shared_ptr`，超时后滞留在队列里的任务不会写已销毁的栈对象。超时说明主脚本卡在原生同步调用里，不带着跑 V8 的线程拆进程，记一条日志后直接以原定退出码结束进程。
   `IsolateHolder` 不在停止任务里销毁，留给 `Runtime` 的析构，在 `HostThread::CleanUp`、线程的消息循环结束之后；否则 V8 的前台任务可能在 isolate 已经 Dispose 之后还跑。
   停止发生在 `Quit()` 与最后一个窗口关闭时，由 `StopHostOnce()` 完成，早于 `//content` 关掉进程内渲染器；`PostMainMessageLoopRun` 只是兜底。
9. 主脚本的 isolate 不是 DevTools 的目标，`--remote-debugging-port` 里看不到它，`web0-cdp` 也连不上。调试靠日志与 `--test` 模式；给它接检查器另立卡。

## 三、测试

这一版用端到端测试，不建单独的 `web0_host_runtime_test`：运行时和客户端一起编，宿主线程、预热与入口都在真实进程里跑；把运行时拆出 Blink 依赖留给 0302 的宿主测试目标。

- 静态导入三层、相对路径、循环依赖、`import.meta.url`。
- 动态 `import()`：拿到模块命名空间，能用它的导出。
- 顶层 await：`await new Promise(r => setTimeout(r, 50))` 之后入口才算完成，应用随后退出。
- 定时器：`setTimeout` 的额外参数、`clearTimeout`、`setInterval` + `clearInterval`、`queueMicrotask` 的先后。
- `../` 逃出应用目录、`https://`、`web0:` 说明符、不存在的模块，各报一个明确的 `Error`，退出码 1。
- 入口顶层抛错：退出码 1，日志里有 `Error: ...`。
- 动态 `import()` 自己（`import('./main.js')`，模块正在求值）：拒绝一个 `Error`，不 FATAL。
- 预热：没有任何窗口时启动脚本照跑；日志里 `render process of the host is ready` 在 `host:` 之前，`gin::IsolateHolder::Initialized()` 之后才起宿主线程。
- 停止：入口完成后没有窗口就退出，挂起的定时器被清掉；停止等待有 2 秒上限。死循环与原生阻塞的用例需要窗口或测试插件来触发，留给 1604 与 0302 一起验。

测试夹具在 `/tmp/web0_1601`：`client.json` 的 `start` 是 `main.js`，`client.json` 用 `--test` 给；页面入口另用 `page.json`。

## 四、相对参考路径

- `./engine/src/gin/public/isolate_holder.h:52`
- `./engine/src/gin/public/isolate_holder.h:68`
- `./engine/src/gin/isolate_holder.cc:168`
- `./engine/src/gin/v8_initializer.cc:563`
- `./engine/src/v8/include/v8-script.h:187`
- `./engine/src/v8/include/v8-script.h:238`
- `./engine/src/v8/include/v8-script.h:259`
- `./engine/src/v8/include/v8-script.h:283`
- `./engine/src/v8/include/v8-callbacks.h:411`
- `./engine/src/v8/include/v8-isolate.h:811`
- `./engine/src/v8/include/v8-isolate.h:830`
- `./engine/src/v8/include/v8-isolate.h:1304`
- `./engine/src/v8/include/v8-context.h:122`
- `./engine/src/v8/include/v8-microtask-queue.h:49`
- `./engine/src/content/browser/site_instance_impl.cc:405`
- `./engine/src/content/browser/site_instance_impl.cc:452`
- `./engine/src/content/browser/service_worker/service_worker_process_manager.cc:177`
- `./engine/src/content/browser/renderer_host/render_process_host_impl.cc:2113`
- `./engine/src/content/browser/renderer_host/render_process_host_impl.cc:5357`
- `./engine/src/content/public/browser/render_process_host.h:224`
- `./engine/src/content/public/browser/render_process_host_observer.h:27`
- `./engine/src/content/renderer/in_process_renderer_thread.cc:30`

## 五、验收标准与执行命令

- `bun script/build.js` 通过。
- `engine/src/buildtools/mac/gn --root=engine/src check engine/out/<build_key> //web0:web0_client` 零错误。
- `/tmp/web0_1601` 的脚本用例全过；`./test.sh` 与 `./sh/clippy.sh` 通过。
