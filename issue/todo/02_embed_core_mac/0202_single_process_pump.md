# 0202 单进程多线程启动与退出

目标包: embed
目标文件: ./embed/client/content_main_delegate.h, ./embed/client/content_main_delegate.cc, ./embed/client/browser_main_parts.h, ./embed/client/browser_main_parts.cc, ./embed/client/content_client.h, ./embed/client/content_client.cc, ./embed/client/browser_client.h, ./embed/client/browser_client.cc, ./patch/singleProcess.js
前置依赖: 0201

## 一、闭环目标

客户端是一个完整的 Chromium 嵌入方：自己的 `ContentMainDelegate` 走标准的启动流程与消息循环，以单进程多线程运行（UI、IO、进程内渲染器、进程内 GPU 四条线程），能正常退出。

## 二、核心设计与规范要求

1. 启动走标准路径：`ContentMainRunner::Run()` 依次调 delegate 的回调，最后进入浏览器主循环。客户端自己拥有消息循环，不接管、不换泵。
2. 单进程开关缺一不可：命令行加 `switches::kSingleProcess`，并在更早处调 `RenderProcessHost::SetRunRendererInProcess(true)`。上游多处直接读命令行开关而不是全局标志，只调后者走不到 GPU 与渲染器的进程内分支。official 构建的桌面版不会自动置位（`browser_main_loop.cc:919` 的注释），delegate 必须显式调用。
3. 单进程不是单线程。渲染器跑在独立的 `Chrome_InProcRendererThread` 上，渲染线程上的回调要回 UI 线程必须投递。GPU 是同进程的独立线程，Mac 与 Windows 上用 UI 类型的消息泵；不加 `--in-process-gpu`。
4. 退出顺序（UI 线程）：先销毁全部 `WebContents`，并保证 `RenderProcessHost::GetCount()` 为 1，多窗口必须共享同一个 `BrowserContext` 的单 host。然后 `BrowserMainRunner::Shutdown()`，最后 `ContentMainRunner::Shutdown()`。渲染线程不析构，GPU 线程随 `GpuProcessHost` 的析构 join，都不用手动停。
5. 单进程下会直接 crash 的三处断言，先由嵌入层兜底而不改上游：非法渲染器消息的 `NOTREACHED`、channel 错误的 `CHECK`、渲染线程的 `TerminateCurrentProcessImmediately`。实测撞到才按 0104 的锚点规则加补丁，`patch/singleProcess.js` 起步为空。
6. 上游把单进程定位为测试与调试模式，Chrome 与 Android WebView 的正式产品都是多进程。这是本产品的既定选择，风险写进 README：没有崩溃隔离，页面内核或插件崩溃就是客户端崩溃。
7. `ContentClient` 负责：附加 scheme（0205）、`SetUserAgent`（客户端名与版本）、资源与 ICU 数据路径、本地化字符串。pak、快照与 ICU 在 `PreSandboxStartup` 里初始化，早于第一条线程。
8. `ContentBrowserClient` 先只放必须覆盖的入口，其余随各卡追加：插件宿主需要的渲染器客户端在 0302，权限与对话框在 0204，协议在 0205。
9. 命令行：客户端自己的开关（路径或网址、`--config`、`--window-size`、`--fullscreen`、`--test`）之外，其余原样交给 Chromium，方便调试。

## 三、测试

- 启动、加载一个本地 HTML、关窗退出，连续 3 次无断言、无死锁、无线程泄漏。
- 开两个窗口后退出，`GetCount()` 始终为 1。
- 空闲 10 分钟 CPU 占用不升高，线程数稳定。

## 四、相对参考路径

- `./engine/src/content/public/common/content_switches.h:183`
- `./engine/src/content/public/common/content_switches.cc:649`
- `./engine/src/content/browser/browser_main_loop.cc:919`
- `./engine/src/content/browser/browser_main_runner_impl.cc:75`
- `./engine/src/content/browser/gpu/gpu_process_host.cc:776`
- `./engine/src/content/browser/renderer_host/render_process_host_impl.cc:1860`
- `./engine/src/content/browser/renderer_host/render_process_host_impl.cc:2116`
- `./engine/src/content/renderer/in_process_renderer_thread.cc:30`
- `./engine/src/content/renderer/render_thread_impl.cc:695-699`
- `./engine/src/content/renderer/render_thread_impl.cc:1268`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> blink_webview:blink_client` 产出客户端，连续启停 3 次无崩溃。
- `bun patch.js --check` 里 singleProcess 规则集为空或全部未打。
