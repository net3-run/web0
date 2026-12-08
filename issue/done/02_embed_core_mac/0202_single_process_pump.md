# 0202 单进程多线程启动与退出

目标包: embed
目标文件: ./embed/client/content_main_delegate.h, ./embed/client/content_main_delegate.cc, ./embed/client/browser_main_parts.h, ./embed/client/browser_main_parts.cc, ./embed/client/content_client.h, ./embed/client/content_client.cc, ./embed/client/browser_client.h, ./embed/client/browser_client.cc, ./embed/client/window.h, ./embed/client/window.cc, ./embed/client/profile.h, ./embed/client/profile.cc, ./embed/platform/native_window.h, ./embed/platform/mac/window_mac.mm, ./embed/platform/mac/application_mac.h, ./embed/platform/mac/application_mac.mm, ./embed/BUILD.gn, ./patch/rule/singleProcess.js, ./patch/rule/contentGn.js
前置依赖: 0201

## 一、闭环目标

客户端是一个完整的 Chromium 嵌入方：自己的 `ContentMainDelegate` 走标准的启动流程与消息循环，以单进程多线程运行（UI、IO、进程内渲染器、进程内 GPU 四条线程），能正常退出。命令行的每个位置参数开一个窗口，加载一个本地文件或一个网址。

## 二、核心设计与规范要求

1. 启动走标准路径：`ContentMainRunner::Run()` 依次调 delegate 的回调，最后进入浏览器主循环。客户端自己拥有消息循环，不接管、不换泵。
2. 单进程开关缺一不可，两处的时机不同。`switches::kSingleProcess` 在 `BasicStartupComplete()` 里加进命令行：`ContentClientInitializer::Set` 在它之后读这个开关，决定建不建 GPU、渲染器与工具进程的 client，上游多处也是直接读命令行开关而不是全局标志。`RenderProcessHost::SetRunRendererInProcess(true)` 在 `PreSandboxStartup()` 里调：它内部要向 `GetContentClient()->browser()` 要应用语言，更早时 browser client 还不存在。非官方品牌的桌面构建上游会自己置位（`browser_main_loop.cc:921`），官方桌面版不会，所以 delegate 必须显式调用，重复调用无害。
3. 单进程不是单线程。渲染器跑在独立的 `Chrome_InProcRendererThread` 上，渲染线程上的回调要回 UI 线程必须投递。GPU 是同进程的独立线程，Mac 与 Windows 上用 UI 类型的消息泵；不加 `--in-process-gpu`。
4. 退出顺序（UI 线程）：最后一个窗口关掉时主循环退出，`PostMainMessageLoopRun()` 里销毁全部 `WebContents`，随后是 `BrowserMainRunner::Shutdown()`，最后 `ContentMainRunner::Shutdown()`。渲染线程不析构，GPU 线程随 `GpuProcessHost` 的析构 join，都不用手动停。多窗口共享同一个 `BrowserContext`，所以至多一个 host：每次关窗用 `RenderProcessHost::AllHostsIterator()` 数一遍，多于一个记错误；最后一页销毁后 host 自己清掉。窗口的销毁投递到消息循环的下一轮，不在原生窗口自己的关闭调用栈里销毁。`Profile` 的析构照 content_shell 的两阶段：先 `NotifyWillBeDestroyed()`，`DependencyManager::PerformInterlockedTwoPhaseShutdown()` 把 context 与它的 key 两边的服务一起关掉，最后 `SimpleKeyMap::Dissociate` 与 `ShutdownStoragePartitions()`。context 的管理器在前、key 的在后，顺序不能换：context 图里的服务可以依赖 key 图里的，反过来不行；两边都是先全部 `Shutdown`、再全部销毁，逐边关会让一边的服务在 `Shutdown` 里摸到另一边已经销毁的服务。
5. 单进程下会直接 crash 的三处断言，先由嵌入层兜底而不改上游：非法渲染器消息的 `NOTREACHED`、channel 错误的 `CHECK`、渲染线程的 `TerminateCurrentProcessImmediately`。实测撞到才按 0104 的锚点规则加补丁，`patch/rule/singleProcess.js` 起步为空。
6. 上游把单进程定位为测试与调试模式，Chrome 与 Android WebView 的正式产品都是多进程。这是本产品的既定选择，风险写进 README：没有崩溃隔离，页面内核或插件崩溃就是客户端崩溃。
7. `ContentClient` 负责：附加 scheme（0205）、资源与 ICU 数据路径、本地化字符串。pak、快照与 ICU 在 `PreSandboxStartup` 里初始化，早于第一条线程。161 没有 `SetUserAgent`，客户端的名字改由 `ContentBrowserClient::GetUserAgent()` 与 `GetUserAgentMetadata()` 给出：在引擎字符串的 `Chrome/` 之前插 `web0/<版本>`，品牌列表多一项；命令行给了 `--user-agent` 就原样用。
8. `ContentBrowserClient` 先只放必须覆盖的入口：`CreateBrowserMainParts` 与第 7 条的两个，其余随各卡追加：插件宿主需要的渲染器客户端在 0302，权限与对话框在 0204，协议在 0205。
9. 命令行：位置参数每个开一个窗口，是网址就照开，否则当作文件路径，相对路径从工作目录算起，没有参数开一个空白页。其余开关原样交给 Chromium，方便调试。`--config`、`--window-size`、`--fullscreen`、`--test` 归 0203。
10. 应用的退出不交给 AppKit：`applicationShouldTerminate:` 跑退出处理并返回 `NSTerminateCancel`，进程只通过自己的主循环结束，关停顺序才留在第 4 条手里。副作用是 AppleScript 的 `quit` 向调用方报「用户已取消」（-128），进程照常退出，自动化脚本要等进程自己结束，不看这条报错。主循环开始前与结束后没有退出处理，`base::RepeatingClosure::Run()` 对空闭包是 `CHECK`，所以先判 `is_null()`：这两段时间里的退出（启动阶段从 Dock 退出、菜单栏的退出）没有效果。
11. 客户端包含的头文件在 GN 里要依赖得到：`gn check //web0:web0_client` 零错误，头文件所在的 target 进 `public_deps`。有一处靠补丁：`content/public/common/content_switches.h` 归 `:switches`，可见性上游写死为 `//content/*`，`gn gen` 就拒绝依赖；另一个装它的 `:static_switches` 注明只给不带 `//content` 的目标用，同链接会重复定义。按 0104 的锚点规则加一条可见性补丁 `patch/rule/contentGn.js`，客户端照常包含真头文件，上游改了开关名也跟得上。命令行里既不是网址也不是文件的参数（目前只有空串）记一条告警后跳过。
12. 窗口在这张卡里是一个裸 `NSWindow`，`Profile` 在内存里，都只为把启动与退出跑通；0203 把这个 `NSWindow` 做完整（总纲第八节第 33 条：macOS 上不换成 `views::Widget`）。没有菜单栏，⌘Q 与 ⌘W 不生效，也归 0203。

## 三、测试

- 启动、加载一个本地 HTML、关窗退出，连续 3 次无断言、无死锁、无线程泄漏。
- 开两个窗口后退出，host 始终只有 1 个。
- 空闲 10 分钟 CPU 占用不升高，线程数稳定。

2026-12-08 实测，构建键 `161.0.8207.0-aarch64-apple-darwin-9b9d4e316b28`，第一次构建：

- 九次启停的退出码都是 0，日志里没有断言与死锁：`file://` 本地页面八次（其中一次同时开两个窗口），`http://` 本地服务的页面一次。每次 32–34 条线程，没有子进程，RSS 148–151 MB，空闲 CPU 0.0%。
- 页面在进程内渲染器里渲染出来了。按窗口编号截图，`file://` 与 `http://` 页面的标题与中文字体都在；页面里的 `<img>` 与 `fetch` 请求到达本地 HTTP 服务。
- 单 host：开两个窗口、关第一个时日志是 `web0: a window closed, 1 render process host alive, 1 window(s) left`；全部关掉后是 `web0: the last window is gone, 0 render process host left`。
- 十二分钟空闲，每两分钟采样一次：两个页面开着不动，线程 31–32 条，RSS 151 MB 不变，前十分钟累计处理器时间从 0.50 秒走到 0.89 秒。

2026-12-09 按两轮审查的意见修改，在同一个构建键上重新构建了两次，下面是最后一次构建上测到的：

- 六次启停的退出码都是 0，日志里没有断言与死锁：本地页面三次、两个窗口一次、`http://` 探针页两次。每次 32–34 条线程，没有子进程，RSS 141–150 MB，空闲 CPU 0.0%，host 的两条日志与上面相同。
- User-Agent：探针页把 `navigator.userAgent` 与 `navigator.userAgentData` 经图片请求报回本地服务。默认时请求头是 `Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) web0/0.1.0 Chrome/161.0.0.0 Safari/537.36`，页面里的值相同；品牌列表是 `web0/0 Chromium/161 Not;A=Brand/24`，平台 `macOS`，`mobile` 为假，`isSecureContext` 为真。给了 `--user-agent="custom/1.0 (test)"` 时请求头原样是这个字符串，品牌列表也按第 7 条用引擎默认的 `Chromium/161 Not;A=Brand/24`。
- 空闲二十分钟（第一次构建的客户端，两个页面开着不动），每分钟采样一次：线程 30–31 条，RSS 151 MB 不变，累计处理器时间从 0.41 秒走到 2.01 秒，是每分钟 0.01–0.25 秒的零星小簇，前后两半没有越来越快，平均不到一个核的 0.2%，退出码 0。
- 空闲的归因（最后一次构建的客户端）：十分钟里系统 `sample` 每 20 毫秒采一次全部线程，31 条线程共 85 万多个线程采样点，栈顶不在四个等待类系统调用（`mach_msg2_trap`、`kevent64`、`__workq_kernreturn`、`__psynch_cvwait`）上的不到 15 个；按线程逐分钟看累计处理器时间的差值，只有第一分钟有一行涨了 0.04 秒，是页面刚加载完的尾巴，其余都低于 0.03 秒。抬头是零星的唤醒，没有持续干活的地方。这一轮之后同一个客户端又开着空闲了 107 分钟（测试脚本最后的 `wait` 没带参数，把客户端也等上了）：累计处理器时间 5.80 秒，折合不到一个核的 0.1%，RSS 148 MB、31 条线程，与十分钟时相同，内存没有随时间涨。这一次的退出码没有被脚本记下，日志里的关停记录与前面各次相同。
- 两轮审查的修改都在这个构建里：`Profile` 两阶段关停、退出句柄判空、头文件依赖与 `gn check`、可见性补丁、补齐直接包含、关停时先摘退出句柄再销毁窗口。`embed/client/main.cc` 的编译告警没有了。
- `bun patch.js --check`：15 条全部已打，`buildMount` 14 条，`contentGn` 1 条；`singleProcess` 规则集为空。`gn check //web0:web0_client` 输出 `Header dependency check OK`。
- 没能自动化的两段：关闭按钮（`windowWillClose:` 之前的半段）与 AppleScript 之外的退出入口，因为界面脚本需要辅助功能权限。已经验证的是与关闭按钮同一个原生路径的 `[window close]`：应用退出时逐个关窗走的就是它，关闭按钮的点击留给 0203 的 ⌘W 与人工验收。
- 自动化截图的前提：窗口开在当前不可见的空间时，系统把它当作遮挡，Chromium 节流到不出帧，截到的是空白。验证时带了 `--disable-backgrounding-occluded-windows --disable-renderer-backgrounding`；0203 的 `--test` 模式自己追加这两个开关，1502 之后走离屏渲染。
- 窗口尺寸的一次意外（2026-12-09，审查修改后的构建）：00:18–00:21 的七次运行，窗口框架是 1024×800，内容区 1024×768；00:24 起每次都是 922×721。用调试器跟过：客户端建窗、居中之后框架是 (352,235) 1024×800，所在屏幕 1728×1117、可用区域 1728×994，放得下；随后窗口服务器送来一个 AppKit 定义事件（`type=KitDefined`、`subtype=4`，窗口被移动，附带的尺寸还是 1024×800），AppKit 在处理它的路上用 `constrainFrameRect:toScreen:` 把框架改成了 (403,267) 922×721。客户端里没有改窗口尺寸的代码，`//content` 里也没有对 `NSWindow` 调尺寸的代码；用同样的参数单独建一个窗口并激活应用，5 秒内框架不变。来源在本机环境、本进程之外，没有再往下追；最后一次构建上（00:40 起）的六次运行又都是 1024×800，期间客户端只改了头文件与关停顺序。这张卡不以窗口尺寸验收，截图脚本改成按「宽度大于 300 点」找窗口。原因是 0203 查到的：那几次运行都在锁屏期间，系统把桌面上的窗口按 0.9 报告，页面里的视口不受影响，见 0203 的测试记录。

## 四、相对参考路径

- `./engine/src/content/public/common/content_switches.h:183`
- `./engine/src/content/public/common/content_switches.cc:649`
- `./engine/src/content/public/common/BUILD.gn:115`
- `./engine/src/content/shell/browser/shell_browser_context.cc:54`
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
- `gn check //web0:web0_client` 零错误：命令是 `cd engine/src && third_party/depot_tools/gn --root=. check <构建目录> //web0:web0_client`。
