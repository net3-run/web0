# 0202 单进程多线程启动与退出

目标包: embed
目标文件: ./embed/client/content_main_delegate.h, ./embed/client/content_main_delegate.cc, ./embed/client/browser_main_parts.h, ./embed/client/browser_main_parts.cc, ./embed/client/content_client.h, ./embed/client/content_client.cc, ./embed/client/browser_client.h, ./embed/client/browser_client.cc, ./embed/client/window.h, ./embed/client/window.cc, ./embed/client/profile.h, ./embed/client/profile.cc, ./embed/platform/native_window.h, ./embed/platform/mac/window_mac.mm, ./embed/platform/mac/application_mac.h, ./embed/platform/mac/application_mac.mm, ./embed/BUILD.gn, ./patch/rule/singleProcess.js
前置依赖: 0201

## 一、闭环目标

客户端是一个完整的 Chromium 嵌入方：自己的 `ContentMainDelegate` 走标准的启动流程与消息循环，以单进程多线程运行（UI、IO、进程内渲染器、进程内 GPU 四条线程），能正常退出。命令行的每个位置参数开一个窗口，加载一个本地文件或一个网址。

## 二、核心设计与规范要求

1. 启动走标准路径：`ContentMainRunner::Run()` 依次调 delegate 的回调，最后进入浏览器主循环。客户端自己拥有消息循环，不接管、不换泵。
2. 单进程开关缺一不可，两处的时机不同。`switches::kSingleProcess` 在 `BasicStartupComplete()` 里加进命令行：`ContentClientInitializer::Set` 在它之后读这个开关，决定建不建 GPU、渲染器与工具进程的 client，上游多处也是直接读命令行开关而不是全局标志。`RenderProcessHost::SetRunRendererInProcess(true)` 在 `PreSandboxStartup()` 里调：它内部要向 `GetContentClient()->browser()` 要应用语言，更早时 browser client 还不存在。非官方品牌的桌面构建上游会自己置位（`browser_main_loop.cc:921`），官方桌面版不会，所以 delegate 必须显式调用，重复调用无害。
3. 单进程不是单线程。渲染器跑在独立的 `Chrome_InProcRendererThread` 上，渲染线程上的回调要回 UI 线程必须投递。GPU 是同进程的独立线程，Mac 与 Windows 上用 UI 类型的消息泵；不加 `--in-process-gpu`。
4. 退出顺序（UI 线程）：最后一个窗口关掉时主循环退出，`PostMainMessageLoopRun()` 里销毁全部 `WebContents`，随后是 `BrowserMainRunner::Shutdown()`，最后 `ContentMainRunner::Shutdown()`。渲染线程不析构，GPU 线程随 `GpuProcessHost` 的析构 join，都不用手动停。多窗口共享同一个 `BrowserContext`，所以至多一个 host：每次关窗用 `RenderProcessHost::AllHostsIterator()` 数一遍，多于一个记错误；最后一页销毁后 host 自己清掉。窗口的销毁投递到消息循环的下一轮，不在原生窗口自己的关闭调用栈里销毁。
5. 单进程下会直接 crash 的三处断言，先由嵌入层兜底而不改上游：非法渲染器消息的 `NOTREACHED`、channel 错误的 `CHECK`、渲染线程的 `TerminateCurrentProcessImmediately`。实测撞到才按 0104 的锚点规则加补丁，`patch/rule/singleProcess.js` 起步为空。
6. 上游把单进程定位为测试与调试模式，Chrome 与 Android WebView 的正式产品都是多进程。这是本产品的既定选择，风险写进 README：没有崩溃隔离，页面内核或插件崩溃就是客户端崩溃。
7. `ContentClient` 负责：附加 scheme（0205）、资源与 ICU 数据路径、本地化字符串。pak、快照与 ICU 在 `PreSandboxStartup` 里初始化，早于第一条线程。161 没有 `SetUserAgent`，客户端的名字改由 `ContentBrowserClient::GetUserAgent()` 与 `GetUserAgentMetadata()` 给出：在引擎字符串的 `Chrome/` 之前插 `web0/<版本>`，品牌列表多一项；命令行给了 `--user-agent` 就原样用。
8. `ContentBrowserClient` 先只放必须覆盖的入口：`CreateBrowserMainParts` 与第 7 条的两个，其余随各卡追加：插件宿主需要的渲染器客户端在 0302，权限与对话框在 0204，协议在 0205。
9. 命令行：位置参数每个开一个窗口，是网址就照开，否则当作文件路径，相对路径从工作目录算起，没有参数开一个空白页。其余开关原样交给 Chromium，方便调试。`--config`、`--window-size`、`--fullscreen`、`--test` 归 0203。
10. 应用的退出不交给 AppKit：`applicationShouldTerminate:` 跑退出处理并返回 `NSTerminateCancel`，进程只通过自己的主循环结束，关停顺序才留在第 4 条手里。副作用是 AppleScript 的 `quit` 向调用方报「用户已取消」（-128），进程照常退出。
11. 窗口在这张卡里是一个裸 `NSWindow`，`Profile` 在内存里，都只为把启动与退出跑通；0203 把窗口换成 `views::Widget`。没有菜单栏，⌘Q 与 ⌘W 不生效，也归 0203。

## 三、测试

- 启动、加载一个本地 HTML、关窗退出，连续 3 次无断言、无死锁、无线程泄漏。
- 开两个窗口后退出，host 始终只有 1 个。
- 空闲 10 分钟 CPU 占用不升高，线程数稳定。

2026-12-08 实测，构建键 `161.0.8207.0-aarch64-apple-darwin-9b9d4e316b28`：

- 九次启停的退出码都是 0，日志里没有断言与死锁：`file://` 本地页面八次（其中一次同时开两个窗口），`http://` 本地服务的页面一次。每次 32–34 条线程，没有子进程，RSS 148–151 MB，空闲 CPU 0.0%。
- 页面在进程内渲染器里渲染出来了。按窗口编号截图，`file://` 与 `http://` 页面的标题与中文字体都在；`navigator.userAgent` 是 `Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) web0/0.1.0 Chrome/161.0.0.0 Safari/537.36`；页面里的 `<img>` 与 `fetch` 请求到达本地 HTTP 服务。
- 单 host：开两个窗口、关第一个时日志是 `web0: a window closed, 1 render process host alive, 1 window(s) left`；全部关掉后是 `web0: the last window is gone, 0 render process host left`。
- 十二分钟空闲，每两分钟采样一次：两个页面开着不动，线程 31–32 条，RSS 151 MB 不变。前十分钟累计处理器时间从 0.50 秒走到 0.89 秒，采样时 CPU 都是 0.0%；第十一到十二分钟之间多了 0.55 秒（采样时 2.5%），来源没有查，复测见下一条。
- `bun patch.js --check`：`singleProcess` 规则集为空，其余 14 条全部已打。
- 没能自动化的两段：关闭按钮（`windowWillClose:` 之前的半段）与 AppleScript 之外的退出入口，因为界面脚本需要辅助功能权限。已经验证的是与关闭按钮同一个原生路径的 `[window close]`：应用退出时逐个关窗走的就是它，关闭按钮的点击留给 0203 的 ⌘W 与人工验收。
- 自动化截图的前提：窗口开在当前不可见的空间时，系统把它当作遮挡，Chromium 节流到不出帧，截到的是空白。验证时带了 `--disable-backgrounding-occluded-windows --disable-renderer-backgrounding`；0203 的 `--test` 模式自己追加这两个开关，1502 之后走离屏渲染。

## 四、相对参考路径

- `./engine/src/content/public/common/content_switches.h:183`
- `./engine/src/content/public/common/content_switches.cc:649`
- `./engine/src/content/app/content_main_runner_impl.cc:581`
- `./engine/src/content/app/content_main_runner_impl.cc:996`
- `./engine/src/content/browser/browser_main_loop.cc:921`
- `./engine/src/content/browser/browser_main_runner_impl.cc:75`
- `./engine/src/content/browser/gpu/gpu_process_host.cc:776`
- `./engine/src/content/browser/renderer_host/render_process_host_impl.cc:1860`
- `./engine/src/content/browser/renderer_host/render_process_host_impl.cc:2116`
- `./engine/src/content/browser/renderer_host/render_process_host_impl.cc:5281`
- `./engine/src/content/renderer/in_process_renderer_thread.cc:30`
- `./engine/src/content/renderer/render_thread_impl.cc:695-699`
- `./engine/src/content/renderer/render_thread_impl.cc:1268`

## 五、验收标准与执行命令

- `bun script/build.js` 产出客户端，连续启停 3 次无崩溃。
- `bun patch.js --check` 里 singleProcess 规则集为空或全部未打。
