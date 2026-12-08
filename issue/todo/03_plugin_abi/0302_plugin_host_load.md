# 0302 宿主：加载插件、登记函数与安装上下文

目标包: embed
目标文件: ./embed/plugin/plugin_host.h, ./embed/plugin/plugin_host.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_context.cc, ./embed/client/renderer_client.h, ./embed/client/renderer_client.cc
前置依赖: 0202, 0301

## 一、闭环目标

客户端启动后把配置里的插件动态库加载进渲染线程，调它们的入口完成登记；每个页面的 V8 上下文创建时，在页面任何脚本运行之前，把白名单来源的插件函数挂到 JS 命名空间上；上下文释放时通知插件并回收它的全部状态。

## 二、核心设计与规范要求

1. 加载时机是 `ContentRendererClient::RenderThreadStarted()`，在渲染线程上做。单进程下渲染器跑在独立的 `Chrome_InProcRendererThread` 上，不是 UI 线程；worker 另有自己的线程和 isolate。库用 `base::LoadNativeLibrary` 加载，每条路径在一个进程里只加载一次。
2. frame 的挂载点是 `RenderFrameObserver::DidCreateScriptContext(context, world_id)`。它在 `LocalWindowProxy::Initialize` 里同步触发，而进入任何脚本之前必然先完成这次初始化，所以页面第一行内联脚本就能看到插件函数。默认只装 `world_id == 0` 的主 world。
3. worker 的挂载点是 `ContentRendererClient::DidInitializeWorkerContextOnWorkerThread(context)`，在 worker 线程、顶层脚本求值之前调。dedicated、shared、service worker 与 worklet 都走这里。
4. 释放用 `WillReleaseScriptContext`。换 document 时 `DidClearWindowObject` 会让主 world 再初始化一次，安装逻辑必须幂等。
5. `PluginContext` 每个 isolate 的每个上下文一个，挂在 `Context` 的 embedder data 上，回调里用当前上下文取回。它持有这个上下文的全部 Rust 侧状态：待完成的 future、句柄、闭包槽。析构时先通知插件，再在 JS 线程上逐个 drop，最后释放句柄。
6. 每个函数描述符对应一个 per-isolate 的 `v8::FunctionTemplate`。V8 会把模板缓存到页面结束，重复创建会泄漏，所以模板建一次放进自己的表；每个上下文只取函数再挂到命名空间对象上。模板的 `data` 放描述符的指针。
7. JS 命名空间是全局的 `blink.<插件名>.<函数名>`，根名字取自客户端配置。
8. 来源白名单：只在来源命中配置的上下文里安装。默认放行 `file://` 与配置的起始来源，跨源子 frame 一律不装。
9. worker 的来源怎么判定先核实：钩子触发时 worker 全局上的 `location` 是否已经可用。不可用就由创建它的 frame 把许可带过去。
10. 安全模型写进文档：插件是进程内完全信任的原生代码，单进程没有沙箱隔离，插件崩溃即客户端崩溃。来源白名单是唯一的隔离手段。
11. 进入插件代码的每个回调都包 `v8::MicrotasksScope(kDoNotRunMicrotasks)` 与 `TryCatch`。插件的 panic 由 0303 的入口转成 JS 异常，不穿过 V8。
12. isolate 归属线程以外的线程不碰 V8。插件的后台线程回到 JS 线程走 0306 的任务投递；`v8::Isolate::RequestInterrupt` 只用来打断长时间脚本，不用来回传结果。

## 三、测试

- 宿主测试目标 `//blink_webview:blink_plugin_host_test`：不依赖 Blink，直接建 isolate，加载测试插件，跑 JS 片段断言结果。
- 页面第一行内联脚本调用插件函数成功。
- 跨源 iframe 里 `blink` 是 `undefined`；worker 里的结果与白名单一致。
- 连续导航 100 次，`PluginContext` 的计数归零。

## 四、相对参考路径

- `./engine/src/content/public/renderer/content_renderer_client.h:103`
- `./engine/src/content/public/renderer/content_renderer_client.h:433`
- `./engine/src/content/public/renderer/render_frame_observer.h:116`
- `./engine/src/content/public/renderer/render_frame_observer.h:118`
- `./engine/src/content/public/renderer/render_frame_observer.h:120`
- `./engine/src/third_party/blink/renderer/bindings/core/v8/local_window_proxy.cc:297`
- `./engine/src/third_party/blink/renderer/core/workers/worker_thread.cc:709`
- `./engine/src/content/renderer/renderer_blink_platform_impl.cc:985`
- `./engine/src/third_party/blink/renderer/core/workers/worker_backing_thread.cc:133`
- `./engine/src/content/renderer/in_process_renderer_thread.cc:30`
- `./engine/src/content/browser/renderer_host/render_process_host_impl.cc:2116`
- `./engine/src/content/renderer/dom_automation_controller.cc:23`
- `./engine/src/gin/function_template.h:428`
- `./engine/src/third_party/blink/renderer/platform/bindings/v8_per_isolate_data.h:153`
- `./engine/src/base/native_library.h:73`
- `./engine/src/v8/include/v8-isolate.h:1340`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> blink_webview:blink_client blink_webview:blink_plugin_host_test` 通过，上述测试全绿。
