# 1605 性能规则与度量

目标包: embed, web0_plugin_window
目标文件: ./embed/client/window_mgr.cc, ./embed/client/host/runtime.cc, ./embed/client/lifecycle.cc, ./crate/builtin/window/src/lib.rs
前置依赖: 1304, 1604

## 一、闭环目标

窗口交互的热路径不走 JS。高频事件到 JS 线程之前先合并，每个窗口每类至多一条在途。没有任何 JS 线程阻塞 UI 线程。每条规则有一条自动化用例，和一个记进基准的数字。

## 二、核心设计与规范要求

1. 原生优先。拖拽靠 CSS `-webkit-app-region`（1304），拖动过程中没有一次 JS 调用；程序化 `dragStart` 一次手势只调一次。页面能用的拖拽在默认能力 `win:write` 里。
2. 事件合并，边沿触发。可合并的是带可覆盖状态的事件：`move`、`resize`、`focus`、`blur`、`show`、`hide`、`title`。合并按状态通道进行，`focus` 与 `blur` 同属一个通道，`show` 与 `hide` 同属一个通道，新状态替换在途的旧状态，JS 收到的是最后一个状态对应的事件。每个目标 JS 线程上，每个窗口每个通道至多一条在途。`ready`、`close`（可以阻止）、`closed`、`unresponsive` 是顺序类事件，不合并。每个 JS 线程另有一个在途总量的上限（初值 4096 条，跨窗口跨通道合计），超过时丢掉最旧的可合并事件并记一次日志，顺序类事件永不丢。
3. 写合并。同一个窗口排队中的边界写入只留最后一条，UI 线程执行时取最新值。读边界始终发到 UI 线程取真值，不用缓存。
4. 批量。`web0.window.set(win, opts)` 一次往返改边界、标题与多个开关，替代连着几次调用。
5. 同步只给纯数据。`cap()`、常量与 `self()` 是同步的。`cap()` 读的是建立上下文时缓存的一份快照，只用来提前提示；平台事实在运行期会变的只有一例（X11 的合成器出现或消失，1304），所以真正的调用总会再判一次，快照过期时的结果是拒绝并说明原因，不会出错。除此之外没有同步的宿主服务调用。
6. 应用代码不上 UI 线程。窗口管理器内部只跑 1301 列出的原生调用，不跑任何闭包。插件经 `env.run_on_ui` 送上 UI 线程的闭包受 1302 的时长限制，文档写明它会影响所有窗口的帧率。
7. 启动。主脚本的运行时在渲染器就绪之后才起；读清单、加载插件与建管理器（启动的第 1、3 步）与渲染器的初始化并行。`open` 有 `show: false`，配合 `ready` 事件可以建好再显，避免先出一帧底色（1303）。
8. 注入的开销。全局 `web0` 是访问器，不访问不绑定（1603）。内置模块绑定的成本记进基准，每个上下文的注入耗时有上限。
9. 透明窗口有额外的合成开销，由应用按需选择，README 写明，不做自动降级。
10. 数字进 1202 的基准，本卡只负责量出来并定初值（Apple Silicon 上的桌面客户端）：
    - 主脚本调一次窗口服务再拿到结果的往返耗时；
    - 从 `open` 返回到 `ready`；
    - 拖动时 UI 线程上单次任务超过 8 毫秒的次数（目标 0），以及渲染帧率；
    - 1 万次移动事件之后，主脚本实际收到的事件数；
    - 主脚本 isolate 带来的常驻内存增量。

## 三、测试

- 宿主测试：对同一个窗口连投 1 万次 `move`，JS 线程空闲时只被调用 1 次，参数是最后一次的值。连投 `focus`、`blur`、`focus`，JS 最后收到的是 `focus`，与真实状态一致。在途总量到上限时丢掉最旧的可合并事件并记日志；`ready`、`close`、`closed` 不合并也不丢。
- 写合并：连排 1000 次边界写入，UI 线程只执行 1 次。
- 端到端（macOS 客户端 `--test`）：页面里 CSS 拖拽区域拖动期间，JS 的调用计数为 0（用一个只做计数的测试插件断言）；拖动中 UI 线程的任务耗时由 1202 的采集脚本给出。
- 基准数字写进 `issue/baseline_mac.md`，与 0202 的空闲数字并列。

## 四、相对参考路径

- `./engine/src/content/public/browser/web_contents.h:1805`
- `./engine/src/content/public/browser/web_contents_delegate.h:903`
- `./engine/src/content/public/browser/browser_thread.h:68`
- `./issue/baseline_mac.md`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 通过，上述测试全绿，基准数字落进 `issue/baseline_mac.md`。
