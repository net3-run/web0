# 1604 启动流程与应用生命周期

目标包: embed, web0_plugin_app
目标文件: ./embed/client/app_start.h, ./embed/client/app_start.cc, ./embed/client/lifecycle.h, ./embed/client/lifecycle.cc, ./embed/client/browser_main_parts.cc, ./crate/builtin/app/src/lib.rs
前置依赖: 0203, 1303, 1603

## 一、闭环目标

应用以主脚本为入口。客户端起好运行时后跑它，由它设置应用名与插件、声明权限、创建初始窗口（移动端是加载唯一的视图），命令行的其余参数交给它。入口只能是脚本，没有页面入口。最后一个窗口关闭后默认退出，托盘或主脚本可以保活。退出沿用 0202 的顺序，只多出主脚本线程的停止。权限与窗口形态没有配置项，都在启动脚本里。

## 二、核心设计与规范要求

1. 启动顺序（UI 线程）：
   1. 读入口，注册 scheme（`app://`、`web0:`），这一步在 content 初始化之前；
   2. 发起渲染器的预热（1601），不等它；
   3. 加载插件动态库，每个进程一次，同时登记内置模块；建窗口管理器（1301）与平台能力表；
   4. 渲染器就绪之后，起主脚本线程、建 isolate、装内置模块；
   5. 跑入口：跑启动脚本；移动端由它调 `load` 决定唯一的视图加载什么。

   第 3 步在第 2 步发起之后立刻做，与渲染器的初始化并行，不等它。
2. 入口只能是 `.js` 或 `.mjs`，它的目录就是 `app://` 的根；位置参数里入口之后的参数整体交给 `arg_li`。没有入口参数时用工作目录或可执行文件旁的 `main.js`（0208）。
3. 权限的时机：启动脚本在建第一个窗口之前调 `allow`。第一次建窗（移动端第一次 `load`）时策略冻结，之后再调 `allow` 抛 `StateError`（1602）。没有 `allow` 调用时只有 `app://localhost` 的隐式规则。
4. 初始窗口：桌面上由 `open(opts)` 建立，形态（透明、无边框、置顶、不进任务栏、穿透）就在 `opts` 里；`show: false` 配合 `ready` 事件可以建好再显，避免先出一帧底色。移动端没有窗口接口，脚本只调 `load(url)`；同一个脚本在两端共用时用 `web0:window` 是否存在来判断平台。
5. 保活。窗口数归零时发 `window_all_closed`。此时没有任何保活来源就进退出流程，有就继续。保活来源有两个：系统托盘里有图标（1305），主脚本调过 `keepAlive(true)`。没有 `keep_alive` 配置项，入口脚本只有 `keepAlive`。
6. 退出流程扩展 0202：
   1. 发 `before_quit`。主脚本可以阻止，最多等 2 秒；超时或没有主脚本就继续；
   2. 关闭全部窗口；
   3. 销毁全部 `WebContents`；
   4. 停主脚本线程并释放 isolate（1601）；
   5. `BrowserMainRunner::Shutdown()`，再 `ContentMainRunner::Shutdown()`。

   `exit(code)` 不发 `before_quit`，从第 2 步直接开始，退出码由参数定。⌘Q 走 0202 的退出处理，进同一个流程。`before_quit`、`new_window`、`window_all_closed`、`unresponsive` 与 `error` 这些事件只发给主脚本，不发给页面，页面被授予 `app:lifecycle` 也一样。
7. `new_window` 接管：页面 `window.open` 一律不建窗口（第十节第 4 小节、1602），UI 线程把请求（目标网址、opener 窗口、窗口参数）发给主脚本。主脚本返回拒绝，或返回一组 `open` 的参数；超时未决按拒绝。没有接管时 http(s) 交给系统浏览器，其余拒绝。
8. 页面无响应：`WebContentsDelegate::RendererUnresponsive`（`./engine/src/content/public/browser/web_contents_delegate.h:478`）先发 `unresponsive` 给主脚本，带上 `window_id`，主脚本可以关掉它，也可以不管。UI 线程与主脚本线程不受页面卡死的影响（总纲第六节），所以这个决定一定做得出来。没有接管时回退到 0204 的提示界面。
9. `--test`（0203、0208）接受一个启动脚本，后面的卡靠它做端到端验证；它走上面完整的启动流程，主脚本照跑，追加防节流的开关，结果的写出沿用 0203 的出口，主脚本的 `console` 走同一个出口。

## 三、测试

- 端到端（macOS 客户端 `--test <入口>`）：`--test main.js` 时主脚本开出的窗口是第一个窗口，`arg_li` 等于命令行里入口之后的参数；`--test index.html` 按 0208 报不是启动脚本。
- 初始形态：启动脚本 `import { open, MODE_PET } from 'web0:window'` 后 `open({ mode: MODE_PET })` 的窗口无边框、透明、置顶、不进任务栏；`open({ transparent: true })` 的窗口背景透出桌面。
- 移动端（Android 或 iOS 的目标构建）：入口是 `main.js` 时脚本调 `load('app://localhost/index.html')`，唯一的视图加载它；`web0:window` 为 `undefined`；不调 `load` 时视图停在空白，等脚本调。
- `new_window` 接管（1602 并入）：页面里 `window.open` 一个 http 地址，主脚本的接管函数返回拒绝时不开窗，返回一组窗口参数时按参数开窗，接管函数不回应时超时按拒绝。
- 保活：关掉最后一个窗口后，有托盘图标时进程不退，托盘图标移除后退出；`keepAlive(true)` 同理，`keepAlive(false)` 之后归零即退。
- 退出顺序：沿用 0202 的用例，多断言一条：主脚本线程在 `BrowserMainRunner::Shutdown()` 之前已经 join。
- 主脚本阻止 `before_quit` 后继续运行；阻止超过 2 秒被忽略；`exit(3)` 的退出码是 3。
- 主脚本入口顶层抛错：stderr 有文件与行号，退出码 1，没有残留窗口。

## 四、相对参考路径

- `./engine/src/content/public/browser/web_contents_delegate.h:240`
- `./engine/src/content/public/browser/web_contents_delegate.h:478`
- `./engine/src/content/browser/renderer_host/render_process_host_impl.cc:1860`
- `./crate/tool/cfg/src/manifest.rs`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 通过，`cargo test -p web0_plugin_app` 全绿，上述端到端用例全过。

### 实现记录

落地（2026-12-12，除 `load` 与托盘保活来源外全部；目标文件与卡片原列不同：`app_start.{h,cc}` 未建，启动流程已是 1601 的 `prewarm_ → StartHost`，本卡只在其上加生命周期）：

- `web0:app` 新导出，只给主脚本（`kAppExportLi` 全部 `kCallerMain`，页面与 worker 被授予 `app:lifecycle` 也拿不到）：`keepAlive(on)`、`exit(code)`（不发 `before_quit`，退出码取参数）、`on(name_or_names, cb)`（一个名字或名字数组，与 `web0:window` 的 `on` 同一约定，返回订阅号，未知名抛 TypeError）、`off(subscription)`。事件词表封闭：`before_quit`、`window_all_closed`、`new_window`、`unresponsive`、`error`。
- 新文件 `embed/client/lifecycle.{h,cc}`（不依赖 //content 与 V8）：`KeepAlive`（来源按位记，Add/Release 幂等）与 `PendingAsk`（未决/已阻止/放行/超时，先到者裁决，重复与迟到答复被忽略）是纯类型；`AppEvents` 是进程级 hub（一把锁），UI 线程问 `HasSubscriber`、`Deliver`、`OpenAsk/AnswerAsk/TimeoutAsk`，主脚本线程 `SetSink/ClearSink/Subscribe/Unsubscribe`。订阅与询问共用一个自增计数器，字值编码的请求 id 在进程存活期不重号。`ProcessKeepAlive()` 即托盘来源的将来入口，本卡不接 ABI（托盘插件卡再接）。
- 退出流程（`BrowserMainParts`）：`BeginExit(code, ask)`，`quitting_` 保证一次一个流程。⌘Q（`RequestQuit`）与归零（`AllWindowsClosed`）都先发 `window_all_closed`（如有订阅）再问 `before_quit`（如有订阅且宿主线程活着），2 秒定时器与回调完成回报先到者裁决；被阻止则 `quitting_` 复位，应用以零窗口继续，不自动再退。`exit(code)` 直接从关窗开始。之后沿用 0202：关全部窗口 → `Quit()`（`StopHostOnce`）→ 循环结束 → `PostMainMessageLoopRun` 销毁 WebContents → `BrowserMainRunner::Shutdown` → `ContentMainRunner::Shutdown`。核对过 `StopHostOnce` 在两处（`Quit` 与 `PostMainMessageLoopRun`）都早于 content 关停，加了 `the host thread of the startup script is stopped` 日志。入口跑完无窗口时同样走保活判定与 `BeginExit`；入口失败仍按 1601 直接退出码 1。
- `new_window` 接管（`window.cc`）：`IsWebContentsCreationOverridden` 仍恒 true。`CreateCustomWebContents` 无订阅者时保持现状（http(s) 交系统浏览器，其余拒绝）；有订阅者时发 `{ url, name, features: {has_width, has_height, width, height}, win: opener 句柄, user_gesture }`（该入口无手势参数，`user_gesture` 取 opener 的 `HasTransientUserActivation`）与 `answer(opts|null)`，一律同步返回 nullptr。answer 在宿主线程用与 `open` 共用的 `ReadOpenOptions` 解析（从 `WindowOpen` 提出的一份解析核），经 `HostServices::new_window_answer` 投回 UI；UI 线程按主脚本 `open` 同一条路 `OpenWindowOnUi → CreateWindowChecked` 建窗，调用者是宿主、全能力，选项没写 url 用请求的 url，没写 parent 用 opener。多个请求各有 id（answer 函数的 External data 存字值 id，与 prevent 同手法），各自 2 秒定时器。
- `unresponsive`：`BrowserMainParts::WindowEvent` 看到 `kUnresponsive` 且有订阅者时另发应用级事件 `{win: 句柄, id, generation}`；无订阅者时 0204 行为不变（日志 + 页面订阅）。
- `error`：定时器回调（`CallWith`）、窗口事件回调（`DeliverHostWindowEvent`）、应用事件回调里 TryCatch 捕到的异常与每个宿主线程任务末尾仍未处理的 Promise 拒绝（`SetPromiseRejectCallback` 记录，`kPromiseHandlerAddedAfterReject` 撤销），都发给 error 订阅者（带 message 与 stack 的 Error 对象）；无订阅者照旧只记日志。error 回调自身抛错只记日志，不再投第二个 error。入口自身的失败仍走退出码 1，不经 error 事件。
- 线程路径：`before_quit` 与 `window_all_closed` UI→宿主（Deliver）→答复/完成回报投回 UI，UI 定时器兜底，先到者裁决；`new_window` 页面 UI 线程→宿主（ask）→宿主 answer→UI 建窗或拒绝；`unresponsive` UI 线程单向→宿主。全部异步，UI 线程不阻塞。

延后（写明，另立卡）：托盘保活来源的 ABI 入口（`ProcessKeepAlive` 已备）；`load(url)` 与移动端整条线；`new_window` 的 `features` 只带尺寸四项，`name` 等其余参数需要时再扩 payload。

new_window 异步建窗的取舍：页面 `window.open` 仍同步得 null（0207 的既定行为），窗口是 ask 决出之后异步建的；被拒与超时都只留日志，页面无从感知差异——这是接管模型固有的。UI 线程上的定时器按 ask 各挂一个，ask 决出即 `CloseAsk`，迟到的 answer 与迟到的超时都读不到已删的询问。

测试清单：

- `embed/plugin/lifecycle_test.cc`（gtest，纯逻辑，无 V8/content）：保活来源幂等与归零判定、进程级保活表、询问状态机（答/阻止/超时先到者裁决、重复 prevent、迟到答复被忽略）、事件词表封闭、hub 订阅增删与无 sink 拒绝、越界 mask 拒绝、hub 询问的答/超时/删除后失名、订阅与询问 id 不重号。主控把它接进 `web0_plugin_host_test`，并把 `embed/client/lifecycle.cc` 加进 `web0_client` 的 sources。
- 端到端夹具 `/tmp/web0_e2e_1604/<用例>/`，约定 `--test <main.js>`，主脚本与页面 console 进标准输出，每例自己收尾：
  - `arg_li`：`--test …/main.js a b` → `host: ARG:["a","b"]`，退出码 0；
  - `new_window_reject`：`host: NEW_WINDOW_ASK:https://example.com/next gesture:false`、`host: REJECT_DONE`，退出码 0，不开窗、不交系统浏览器；
  - `new_window_accept`：`host: NEW_WINDOW_ASK:…opener:1`、`info: SECOND_WINDOW_LOADED (app://localhost/second.js:1)`、`host: ACCEPT_DONE`，退出码 0；
  - `new_window_timeout`：`host: NEW_WINDOW_ASK:https://example.com/next`、（客户端日志 stderr 一行 nobody answered）、2 秒后 `host: TIMEOUT_DONE`，退出码 0；
  - `keep_alive`：`host: KEEP_ALIVE_SURVIVED`（关窗后进程仍在）、`host: CLOSING_LAST`、进程退出码 0，`host: FAIL:still alive` 不出现；
  - `before_quit_block`：`host: BEFORE_QUIT_PREVENTED`、`host: STILL_RUNNING`、`host: BEFORE_QUIT_PASSED`，退出码 0；
  - `exit_code`：`host: EXITING:3`，退出码 3；
  - `entry_throw`：`host: ABOUT_TO_THROW` 与 `host: Error: boom at entry (app://localhost/main.js:3)`，退出码 1，无残留窗口；
  - `error_event`：`host: ERROR_EVENT:from timer`、`host: ERROR_EVENT:from promise`，退出码 0；
  - `unresponsive`：`host: UNRESPONSIVE:<id>` 后进程退出码 0。注意 Chromium 只在输入事件等不到 ack 时判 unresponsive（`kOnInputEventAckTimeout`），纯 `--test` 无输入不会触发：要验它需 0204 的合成鼠标事件落在窗口上，否则 20 秒后以 `host: FAIL:no unresponsive event` 退出码 1 收尾（夹具已注明）。
