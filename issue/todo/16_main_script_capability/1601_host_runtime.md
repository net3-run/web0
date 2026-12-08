# 1601 主脚本运行时：宿主线程与 isolate

目标包: embed
目标文件: ./embed/client/host/host_thread.h, ./embed/client/host/host_thread.cc, ./embed/client/host/runtime.h, ./embed/client/host/runtime.cc, ./embed/client/host/module_loader.h, ./embed/client/host/module_loader.cc, ./embed/client/host/prewarm.h, ./embed/client/host/prewarm.cc, ./embed/client/browser_main_parts.cc, ./embed/BUILD.gn
前置依赖: 0202, 0205

## 一、闭环目标

主脚本跑在一条自己的线程与一个不依赖 Blink 的 isolate 上：能静态与动态导入 `app://` 下的 ES 模块，能用顶层 await、定时器、微任务与 `console`。应用逻辑不占 UI 线程，也不与任何窗口的页面 JS 共用线程。渲染器预热之后才建 isolate，退出时先于 content 的关闭步骤释放。

## 二、核心设计与规范要求

1. 线程与归属：`base::Thread`（默认消息泵）承载主脚本，线程名 `Web0Host`。isolate 的创建、进入、运行与销毁都只在这条线程上；UI 线程只持有它的任务队列与一个停止开关。其余线程不碰这个 isolate，与 0302 第 10 条对页面 isolate 的要求相同；唯一的例外是停止时的一次 `TerminateExecution`，见第 7 条。
2. isolate 不走 Blink：照 Chromium 给 PDFium 与 ProxyResolver 建隔离区的方式，用 `gin::IsolateHolder`，类型 `IsolateType::kUtility`（`./engine/src/gin/public/isolate_holder.h:68`）。`Atomics.wait` 要单独关：构造时显式传 `AllowAtomicsWaitMode::kDisallowAtomicsWait`（`./engine/src/gin/public/isolate_holder.h:52`），两参和三参的构造传的都是允许。上下文自带微任务队列（`v8::Context::New` 的 `microtask_queue` 参数，`./engine/src/v8/include/v8-context.h:122`），策略 `kAuto`，每次任务或回调结束自动清空微任务，宿主不手写检查点。
3. 必须先预热渲染器。`gin::V8Initializer::Initialize` 是进程级的一次性守卫（`./engine/src/gin/v8_initializer.cc:563`），单进程下由渲染线程上的 Blink 调它，而渲染线程要到第一个 `RenderProcessHostImpl` 启动时才创建（`./engine/src/content/browser/renderer_host/render_process_host_impl.cc:2113`）。所以启动时一个窗口都没有，V8 也还没初始化。客户端也不得抢先自己初始化：先到的那一次决定全部 V8 标志，Blink 随后设的标志会被守卫整段跳过。做法是在 UI 线程上建一个 `SiteInstance`，`GetOrCreateProcess` 建出进程内 host（`./engine/src/content/browser/site_instance_impl.cc:405`），再显式调它的 `Init()` 启动（新 host 建出来时并不自动启动；Service Worker 的进程管理器就是这么做的，`./engine/src/content/browser/service_worker/service_worker_process_manager.cc:177`），用 `RenderProcessHost::AddObserver`（`./engine/src/content/public/browser/render_process_host.h:224`）等 `RenderProcessReady`（`./engine/src/content/public/browser/render_process_host_observer.h:27`），就绪后才起主脚本线程。预热用的 `SiteInstance` 由客户端一直持有到应用结束：单进程下进程上限恒为已满（`./engine/src/content/browser/renderer_host/render_process_host_impl.cc:5357`），之后的窗口都复用这一个进程。
4. 运行时的全局只有这几样，其余都由插件给：
   - `console`：`gin::Console::Register`（`./engine/src/gin/modules/console.h:17`），输出进客户端日志，前缀 `host`；
   - `setTimeout`、`setInterval`、`clearTimeout`、`clearInterval`、`queueMicrotask`：投到主脚本线程自己的任务队列，回调包 `TryCatch`；
   - `import.meta.url`：`v8::Isolate::SetHostInitializeImportMetaObjectCallback`（`./engine/src/v8/include/v8-isolate.h:830`）；
   - 动态 `import()`：`SetHostImportModuleDynamicallyCallback`（`./engine/src/v8/include/v8-isolate.h:811`，回调类型在 `./engine/src/v8/include/v8-callbacks.h:411`）。

   没有 DOM、`fetch` 与 `TextEncoder`，主脚本要联网或编码时用插件。
5. 模块加载器只认 `app://`，与 0205 共用同一套路径安全解析（拒绝 `..`、符号链接逃逸与绝对路径），解析函数从 `protocol_factory` 里提出来共用，不抄第二份。相对说明符按引用者的 URL 解析；按 URL 缓存已编译的 `v8::Module`（`./engine/src/v8/include/v8-script.h:187`），循环依赖交给 V8。静态导入走 `v8::Module::InstantiateModule` 的解析回调（`./engine/src/v8/include/v8-script.h:238`、`:259`），求值走 `v8::Module::Evaluate`（`./engine/src/v8/include/v8-script.h:283`），它返回的 Promise 用来接顶层 await。`web0:<模块>` 由 1603 接管，其余 scheme 一律抛 `Error`。
6. 入口的求值 Promise 被拒绝（顶层抛错，或顶层 await 拒绝）时：记一条带文件与行号的错误，按 1604 的退出流程结束，退出码 1。入口跑完之后才发生的未捕获异常与未处理的拒绝只记日志，并发 1603 的 `error` 事件（1603 落地之前只记日志），不结束应用。
7. 停止顺序：UI 线程发出停止信号，并对 isolate 调一次 `TerminateExecution()`（`./engine/src/v8/include/v8-isolate.h:1304`，注释写明任何线程都能调，这是 UI 线程对它唯一的一次 V8 调用），正在跑的长脚本因此被打断。主脚本线程随后跑到停止任务：不再取别的任务，清掉未触发的定时器，释放上下文上由 1603 挂的 `PluginContext`（顺序照 0304），在本线程销毁 `IsolateHolder`，然后发出完成信号。这一步排在 0202 退出顺序里「销毁全部 `WebContents`」之后、「`BrowserMainRunner::Shutdown()`」之前，早于进程内渲染器的关闭。UI 线程等完成信号有上限时间（初值 2 秒）。超时说明主脚本线程卡在一次原生的同步调用里（比如插件的阻塞调用），这时不往下走 `Shutdown()`：带着一条还在跑 V8 的线程拆进程，是释放后使用。做法是记一条日志，直接以原定的退出码结束进程。
8. 主脚本的 isolate 不是 DevTools 的目标，`--remote-debugging-port` 里看不到它，`web0-cdp` 也连不上。调试靠日志与 `--test` 模式；给它接检查器另立卡。

## 三、测试

- 宿主测试目标 `//web0:web0_host_runtime_test`，不依赖 Blink：在线程上建运行时并跑一段脚本，覆盖静态导入三层、动态导入、顶层 await、循环依赖、相对路径、定时器与微任务的先后顺序、`console` 输出被接住、`import.meta.url` 的值。
- 入口顶层抛错：求值 Promise 被拒绝，拿到文件与行号。入口完成之后的未捕获异常不改变运行状态。
- 加载器拒绝：`../` 逃出应用目录、绝对路径、`https://` 与 `file:` 说明符，各报一个明确的 `Error`。
- 预热：客户端在没有任何窗口时启动，断言主脚本线程开始跑的时候 `RenderProcessHost` 已经就绪，日志里 V8 只初始化一次。
- 停止：带着挂起的定时器与未决的顶层 await 停止，线程在时限内退出，地址消毒器下无泄漏、无释放后使用。
- 停止时主脚本在死循环里：脚本被打断，线程在时限内退出。
- 停止时主脚本卡在一次原生的同步调用里（用一个只做阻塞的测试插件）：超时后进程以原定的退出码结束，没有崩溃，日志里有那一条记录。

## 四、相对参考路径

- `./engine/src/gin/public/isolate_holder.h:52`
- `./engine/src/gin/public/isolate_holder.h:68`
- `./engine/src/gin/isolate_holder.cc:168`
- `./engine/src/gin/v8_initializer.cc:563`
- `./engine/src/gin/modules/console.h:17`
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
- `./engine/src/content/browser/service_worker/service_worker_process_manager.cc:177`
- `./engine/src/content/browser/renderer_host/render_process_host_impl.cc:2113`
- `./engine/src/content/browser/renderer_host/render_process_host_impl.cc:5357`
- `./engine/src/content/public/browser/render_process_host.h:224`
- `./engine/src/content/public/browser/render_process_host_observer.h:27`
- `./engine/src/content/renderer/in_process_renderer_thread.cc:30`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0 web0:web0_host_runtime_test` 通过，上述测试全绿。
