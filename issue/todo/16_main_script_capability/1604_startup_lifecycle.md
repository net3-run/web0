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
7. `new_window` 接管：页面 `window.open` 一律不建窗口（0207），UI 线程把请求（目标网址、opener 窗口、窗口参数）发给主脚本。主脚本返回拒绝，或返回一组 `open` 的参数；超时未决按拒绝。没有接管时 http(s) 交给系统浏览器，其余拒绝。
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
