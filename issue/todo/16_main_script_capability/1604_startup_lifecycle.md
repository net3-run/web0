# 1604 启动流程与应用生命周期

目标包: embed, web0_cfg
目标文件: ./embed/client/app_start.h, ./embed/client/app_start.cc, ./embed/client/lifecycle.h, ./embed/client/lifecycle.cc, ./embed/client/browser_main_parts.cc, ./embed/client/config.h, ./embed/client/config.cc, ./crate/tool/cfg/src/manifest.rs, ./crate/tool/cfg/src/lib.rs
前置依赖: 0203, 1303, 1603

## 一、闭环目标

应用以主脚本为入口。清单的 `start` 是脚本时，客户端起好运行时后跑它，由它创建初始窗口，命令行的其余参数交给它；`start` 是页面时保持 0203 的行为，隐式开一个窗口。最后一个窗口关闭后默认退出，托盘或主脚本可以保活。退出沿用 0202 的顺序，只多出主脚本线程的停止。

## 二、核心设计与规范要求

1. 启动顺序（UI 线程）：
   1. 读清单，注册 scheme（`app://`、`web0:`），这一步在 content 初始化之前；
   2. 发起渲染器的预热（1601），不等它；
   3. 加载插件动态库，每个进程一次，同时登记内置模块；建窗口管理器（1301）、平台能力表与策略表（1602）；
   4. 渲染器就绪之后，起主脚本线程、建 isolate、装内置模块；
   5. 跑入口：`start` 是脚本就跑脚本，是页面就按清单的 `window` 开一个窗口。

   第 3 步在第 2 步发起之后立刻做，与渲染器的初始化并行，不等它。
2. 入口按扩展名判定：`.js` 与 `.mjs` 是脚本，相对 `app` 目录（也就是 `app://` 的根）解析；其余是页面或网址。有主脚本时，命令行里目标之后的参数不再各开一个窗口，整体交给 `web0.app.arg_li`；没有主脚本时保持 0202 的行为，位置参数每个开一个窗口。
3. 保活。窗口数归零时发 `window_all_closed`。此时没有任何保活来源就进退出流程，有就继续。保活来源有两个：系统托盘里有图标（1305），主脚本调过 `web0.app.keepAlive(true)`。清单的 `keep_alive: true` 是第二个来源的清单写法，等价于启动时先调一次 `keepAlive(true)`。macOS 上「关掉全部窗口应用还在」是平台惯例，这里不默认开，要常驻的应用显式写一行。
4. 退出流程扩展 0202：
   1. 发 `before_quit`。主脚本可以阻止，最多等 2 秒；超时或没有主脚本就继续；
   2. 关闭全部窗口；
   3. 销毁全部 `WebContents`；
   4. 停主脚本线程并释放 isolate（1601）；
   5. `BrowserMainRunner::Shutdown()`，再 `ContentMainRunner::Shutdown()`。

   `web0.app.exit(code)` 不发 `before_quit`，从第 2 步直接开始，退出码由参数定。⌘Q 走 0202 的退出处理，进同一个流程。`before_quit`、`new_window`、`window_all_closed`、`unresponsive` 与 `error` 这些事件只发给主脚本，不发给页面，页面被授予 `app:lifecycle` 也一样。
5. 页面无响应：`WebContentsDelegate::RendererUnresponsive`（`./engine/src/content/public/browser/web_contents_delegate.h:478`）先发 `unresponsive` 给主脚本，带上 `window_id`，主脚本可以关掉它，也可以不管。UI 线程与主脚本线程不受页面卡死的影响（总纲第六节），所以这个决定一定做得出来。没有主脚本时回退到 0204 的提示界面。
6. 清单新增字段，全部可选、带默认值，`web0_cfg` 同步加（清单是 `deny_unknown_fields`，不加字段就写不进去）：
   - `cap_li`：入口窗口的能力集合，不写是默认集；
   - `keep_alive`：布尔，默认 `false`；
   - `window` 增加形态字段 `transparent`、`on_top`、`skip_taskbar`、`resizable`，由 1303 的预设与开关解释。

   生成的 `client.json` 相应多出这几个键。0203 的读取向后兼容，旧配置照常能跑。
7. `--test`（0203）接受页面或清单，后面的卡靠它做端到端验证。给页面时不读清单、不起主脚本线程，和 0203 一样；给清单时走上面完整的启动流程，主脚本照跑。两种都追加防节流的开关，结果的写出沿用 0203 的出口，主脚本的 `console` 走同一个出口。

## 三、测试

- `cargo test -p web0_cfg`：新字段的默认值、显式值与写错的类型；旧清单（没有这几个键）照常解析。
- 端到端（macOS 客户端 `--test <清单>`）：`start: "main.js"` 时主脚本开出的窗口是第一个窗口，`web0.app.arg_li` 等于命令行里目标之后的参数；`start` 是页面时隐式开一个窗口，行为与 0203 相同。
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

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 通过，`cargo test -p web0_cfg` 全绿，上述端到端用例全过。
