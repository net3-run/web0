# 1303 窗口插件：web0:window 与形态预设

目标包: embed, web0_plugin_sys, web0_plugin
目标文件: ./embed/include/web0_plugin.h, ./embed/plugin/builtin.h, ./embed/plugin/builtin.cc, ./embed/plugin/host_service.h, ./embed/plugin/host_service.cc, ./embed/plugin/plugin_context.cc, ./embed/plugin/plugin_loader.cc, ./embed/plugin/plugin_host_test.cc, ./embed/client/host_service_ui.h, ./embed/client/host_service_ui.cc, ./embed/client/window_mgr.h, ./embed/client/window_mgr.cc, ./embed/client/window.h, ./embed/client/window.cc, ./embed/client/window_create.cc, ./embed/client/host/window_open.h, ./embed/client/host/runtime.cc, ./embed/platform/native_window.h, ./embed/platform/mac/window_mac.h, ./embed/platform/mac/window_mac.mm, ./crate/sdk/plugin_sys/src/lib.rs, ./crate/sdk/plugin/src/host.rs, ./crate/sdk/plugin/tests/value.rs
前置依赖: 0308, 0309, 1302, 1603

> 实现口径（认领时修订）：`web0:window` 不再是 Rust 插件 crate。1603 交付的内置模块机制是唯一路径——主脚本由 `embed/client/host/` 合成模块，页面与 worker 由 `PluginLoader` 生成 ESM 源码加 `PluginContext::BindBuiltin` 懒绑定，导出表与能力裁剪在 `embed/plugin/builtin.{h,cc}`。JSDoc 存根不再经 `pluginBuild.js` 产出，模块的接口即 `kWindowExportLi` 与本卡第五条的示例。

## 一、闭环目标

交付内置模块 `web0:window`（保留名，以 `import { open } from 'web0:window'` 使用，不用配置，只在桌面平台存在）。主脚本用它创建任意形态的窗口；应用页面默认就能移动、最小化、改自己的窗口。接口是纯函数加不透明句柄：预设常量管常见形态，布尔开关管个别差异，平台不支持就拒绝并说明原因。拖拽由页面自己的 pointer 事件加 `move` 完成，模块里没有 `dragStart`，也没有 `-webkit-app-region`。

## 二、核心设计与规范要求

1. 形态是预设常量加正交开关，用数值常量不用魔法字符串（`./skill/js.md`）：
   - `MODE_NORMAL`：带装饰，可缩放，进任务栏；
   - `MODE_FRAMELESS`：无装饰；
   - `MODE_TRANSPARENT`：无装饰加透明背景；
   - `MODE_TOOL`：工具窗，无装饰、置顶、不进任务栏；
   - `MODE_PET`：无装饰、透明、置顶、不进任务栏，电子宠物与悬浮挂件用；
   - `MODE_FULLSCREEN`：全屏。

   开关都是可选的布尔值，写了就覆盖预设：`decorated`、`transparent`、`on_top`、`skip_taskbar`、`resizable`、`focusable`、`accept_events`（`false` 即鼠标穿透）。互相冲突的组合（Windows 上可缩放加透明，`./engine/src/ui/views/widget/widget.h:365`，见 1304）在创建时拒绝。
2. 窗口类别 `trust`：`TRUST_APP`（默认）或 `TRUST_WEB`，含义与限制见 1602 第 6 条。`url` 是相对 `app` 目录的路径，或一个完整网址。
3. `open(opts) -> Promise<Own<Win>>`，只在桌面平台导出。`opts` 除了 `mode`、`trust`、`url`，还有第 1 条的七个开关，以及：`width`、`height`、`x`、`y`、`min_width`、`min_height`、`max_width`、`max_height`、`center`、`title`、`icon`、`background`、`show`、`parent`、`nav`、`cap_li`。`nav` 是 `NAV_EXTERNAL`（默认）、`NAV_DENY`、`NAV_ALLOW` 之一，含义见 1602 第 6 条。类别与去向都是封闭的枚举，所以和预设一样用数值常量。请求了当前平台不支持的形态时拒绝，消息点名是哪一个开关、为什么。启动脚本用它建初始窗口，透明、无边框、置顶这些形态就在 `opts` 里。
4. 句柄与纯函数。`Win` 实现 `Resource`（0304），页面只能拿到 `self()` 给的自己的窗口。名字里 `bounds` 是矩形的固定说法，`accept_events` 沿用 Chromium 的字段名，这两处保留复数，其余不带复数：
   - `self()`：本上下文所属窗口的句柄，同步，同一上下文里是同一个对象；
   - `close(win)`；
   - `bounds(win)` 与 `boundsSet(win, [x, y, width, height])`：内容区的矩形，`x`、`y` 是内容区左上角在屏幕上的位置，单位是 CSS 像素；
   - `move(win, [x, y])`：只改内容区原点，热路径，坐标与 `bounds` 同一套；
   - `drag(win)`：启动一次系统原生的窗口移动，只给没有 `move` 的平台（Wayland）用；有 `move` 的平台也可以调，但页面默认不用；
   - `set(win, opts)`：一次往返改边界、标题与多个开关（1605）；
   - `show(win)`、`hide(win)`、`minimize(win)`、`maximize(win)`、`restore(win)`、`focus(win)`；
   - `shapeSet(win, opts)`：运行期切换 `transparent`、`on_top`、`skip_taskbar`、`accept_events`、`forward_mouse`、`decorated`；
   - `on(win, kind, cb)`：`kind` 是 `ready`、`move`、`resize`、`focus`、`blur`、`show`、`hide`、`close`（可以阻止）、`closed`、`unresponsive`、`title` 之一。回调经 0304 的 `v8::Private` 私有槽挂在 `win` 上防环，返回取消函数；
   - `cap()`：同步，平台能力表，含 `move`、`drag`、`ignore_mouse`、`forward_mouse`、`multi_window`、`transparent`、`on_top` 等。
5. 拖拽的写法由模块文档给出，页面自己实现：
   ```js
   import { self, move } from 'web0:window'

   const win = self()
   const bar = document.querySelector('#bar')
   bar.addEventListener('pointerdown', (e) => {
     if (e.button !== 0) return
     bar.setPointerCapture(e.pointerId)
     const grab_x = e.clientX
     const grab_y = e.clientY
     const on_move = (ev) => {
       move(win, [ev.screenX - grab_x, ev.screenY - grab_y])
     }
     const on_end = (ev) => {
       bar.removeEventListener('pointermove', on_move)
       bar.removeEventListener('pointerup', on_end)
       bar.removeEventListener('pointercancel', on_end)
       if (bar.hasPointerCapture(ev.pointerId)) bar.releasePointerCapture(ev.pointerId)
     }
     bar.addEventListener('pointermove', on_move)
     bar.addEventListener('pointerup', on_end)
     bar.addEventListener('pointercancel', on_end)
   })
   ```
   `move` 不 `await`：宿主对同一个窗口的写入只留最后一条，UI 线程每次手势只做一次 `setFrame`。手柄上写 `touch-action: none` 与 `user-select: none`。`screenX - clientX` 是内容区原点，窗口移动后下一次事件会给出新的值，公式自校正。
   平台没有 `move`（`cap().move` 为假）时换成一次原生移动：`pointerdown` 里调 `drag(win)`，之后不再监听 `pointermove`，系统自己跟手。
6. 透明不等于透传。透明背景仍然接收点击；要透传就 `shapeSet(win, { accept_events: false })`。`forward_mouse: true` 让页面在透传期间仍收到 `mousemove`，应用用它判断指针是否回到不透明的元素或像素上，再 `accept_events: true`。逐像素的 alpha 判定由应用自己算（`elementFromPoint` 或 canvas 的 `getImageData`），客户端不读合成后的像素。macOS 支持 `forward_mouse`；Windows 的第一版不做，Linux 没有；应用在这些平台上用托盘或快捷键切回互动模式。
7. 页面与主脚本互发消息：`send(win, channel, data)`（主脚本发给页面）、`onMsg(win, channel, cb)`（页面收）、`postHost(channel, data)`（页面发给主脚本）、`onHostMsg(channel, cb)`（主脚本收，回调收到发送窗口的句柄与数据，即 `cb(win, data)`）。数据经结构化克隆，只传可克隆的值。页面侧需要 `msg:host`。
8. 默认能力是 `win:read` 与 `win:write`（1602），所以页面不用任何配置就能 `move(self(), [x, y])` 与 `minimize(self())`。`open`、`shapeSet`、操作别的窗口与消息要显式授予。函数对象按能力裁剪（1603），页面拿不到的函数是 `undefined`。
9. `ready` 的含义是窗口创建完成，并且首个文档加载完成（`DocumentOnLoadCompletedInPrimaryMainFrame`，`./engine/src/content/public/browser/web_contents_observer.h:481`）。`show: false` 的窗口由主脚本在 `ready` 之后自己 `show`；透明窗口默认先建后显，避免先出一帧底色。
10. 移动端没有这个模块：`web0:window` 是 `undefined`，`web0:window` 的导入被拒绝，能力表里 `multi_window`、`move`、`drag`、`ignore_mouse` 都是假。启动脚本用 `load(url)` 决定唯一的视图加载什么（1603、1604）。
11. 通过 0309 `script/pluginBuild.js` 编译，产出带完整 JSDoc 的 `web0:window.js` 存根。存根供 `import ... from 'web0:window'` 使用（1603），里面带一段第 5 条的拖拽示例。

## 三、测试

- 假宿主测试 `cargo test -p web0_plugin_window`：预设展开成开关的组合；冲突组合被拒绝；`Win` 资源释放；`set` 的批量参数；`move` 的坐标与 `bounds` 一致；`NotAllowed` 到 JS `Error` 的转换；移动端不导出 `open`。
- 端到端（macOS 客户端 `--test <入口>`，经主脚本）：主脚本开一个 `MODE_PET` 窗口与一个 `MODE_NORMAL` 窗口；页面里不写 import 就用第 5 条的代码拖动窗口与最小化自己，窗口跟手且松手后停在最后的位置；`send` 与 `onMsg` 往返一次，主脚本的 `onHostMsg` 回调里能认出是哪个窗口发来的；关闭后句柄二次操作报 `resource closed`。
- 透传：宠物页 `shapeSet(self(), { accept_events: false, forward_mouse: true })` 之后点在透明背景上的鼠标落到下面的窗口；指针移到不透明像素上时页面收到 `mousemove`，切回 `accept_events: true` 后能拖动。
- Wayland（`cap().move` 为假、`cap().drag` 为真）：第 5 条的代码走 `drag(self())`，窗口随系统移动。
- 页面没有 `win:create` 时 `open` 是 `undefined`；显式授予后能开窗，给新窗口的能力超出自己的范围时被拒绝。
- 模拟没有多窗口能力的平台：`MODE_PET` 明确拒绝，不静默降级；`move` 在该平台拒绝并说明原因。

## 四、相对参考路径

- `./crate/sdk/plugin/src/lib.rs`
- `./script/pluginBuild.js`
- `./engine/src/ui/views/widget/widget.h:243`
- `./engine/src/ui/views/widget/widget.h:265`
- `./engine/src/ui/views/widget/widget.h:365`
- `./engine/src/content/public/browser/web_contents_observer.h:481`

## 五、验收标准与执行命令

- `bun script/pluginBuild.js` 构建 `plugin_window` 通过并生成 `web0:window.js`，`cargo test -p web0_plugin_window` 全绿，客户端端到端用例全过。

### 实现记录（本轮，除消息通道外）

本轮交付 1303 除消息通道（send/onMsg/postHost/onHostMsg）外的全部：

- ABI 升 `0x00010008`（卡片原写 0x00010007，该 minor 已被 0308 的回调组占用，按「一卡一 minor」顺延，只追加）：`window_options_t` 追加 mode/min/max/x/y/center/title/background/skip_taskbar/show/parent；宿主表追加 `window_title_get`/`window_title_set`/`window_focus`/`window_minimize`/`window_maximize`/`window_restore`/`window_set`；事件补 `READY`/`CLOSE`/`TITLE`/`UNRESPONSIVE`（`EVENT_ALL = 0x7ff`）；形状位补 `FOCUSABLE`；mode 预设常量进头文件。plugin_sys、layout.rs、probe.c、window_check 同步。
- SDK：`Window` 加 `title`/`set_title`/`focus`/`minimize`/`maximize`/`restore`/`set` 与 `WindowChange`；`WindowOptions` 加 mode/min_size/max_size/origin/title/background/show/parent；事件种类补全（`WindowEventKind::abi()` 供掩码）；假宿主与新入口/新事件/短表用例。
- 页面模块：`kWindowExportLi` 加 title/minimize/maximize/restore/focus/set/cap 与 11 个数值常量（cap 0，不计入「裁完为空」判据）；句柄为不透明对象（v8::Private 存 id+generation，JS 读不到）；`cap()` 同步取已发布能力快照；事件对象带 `title`，`close` 回调多收 `prevent()`。
- close 可阻止：NSWindow `windowShouldClose:` 问 `Window::CloseAsk` → `WindowManager::RequestClose` → `HostService::RequestClose`：有 close 订阅则逐个投 close 事件（每订阅一份，回调在订阅者线程跑完再回报 UI），全部跑完或 2 秒超时先到者决定，任一 prevent 置位则保留窗口，否则走 `Window::Close` 现路；无订阅同步放行。UI 线程不阻塞。
- 事件链：Window override `DocumentOnLoadCompletedInPrimaryMainFrame` 发 ready（仅首个文档）、`TitleWasSet`/`SetTitle` 发 title（带新标题）、`RendererUnresponsive` 发 unresponsive；经 `WindowManager::OnWindowKind` → BrowserMainParts → HostServiceUi → HostService 既有合并槽位（`kEventKindCount = 11`）。
- open opts：页面（ABI 结构）与主脚本（v8 对象）两条入口走同一个校验核 `CreateWindowChecked`（window_create.cc）：`ExpandWindowMode` 展开预设、开关覆盖预设位、`SkipTaskbarStatus`/`ShapeBitsStatus` 按平台拒绝并点名开关、trust/privileged 形状校验沿用 1602；支持 x/y/center/min/max/title/background/show/parent（parent 经 NativeWindow `AddChildWindow`）。
- 主脚本：Runtime 注册 kind=host 的服务调用者，window 函数经 `StartOp` + waker 回宿主线程 drain；`MakeBuiltinExport` 补 title/minimize/maximize/restore/focus/set/cap/常量；`open` 兑换句柄对象。
- `Window::SetContentsBounds` 旁路已修：改走 `WindowManager::SetBounds`（与插件写共用合并队列）。
- 测试：`cargo nextest -p web0_plugin_sys -p web0_plugin` 109 全绿，clippy `-D warnings` 干净；plugin_host_test 新增 1303 op 投递/`set` 参数/新事件槽位/close 请求（无订阅放行、prevent 保窗、不 prevent 放行、超时放行、请求 id 贯通）与 WindowActionOf/ExpandWindowMode 纯函数用例。C++ 编译归主控。
- 留给下一轮：消息通道四函数；页面/主脚本端到端真机用例（1306）；`WindowManager::Create` 的 parent 缺失拒绝已有日志（未返回 ABI 码）。

### 实现记录（端到端补齐轮）

端到端发现主脚本侧两处缺口，本轮补齐：

- 主脚本窗口函数补到与页面同一张导出表的全部函数：`bounds`（结算为数组 `[x, y, width, height]`）、`close`/`show`/`hide`/`drag`（win 在前）、`move(x, y, win?)`/`boundsSet(rect, win?)`/`ignoreMouse(ignore, forward, win?)`/`shapeSet(开关, win?)`（win 在后，参数形态与页面逐条一致）、`on(kinds, cb, win?)`/`off(subscription)`（同步答订阅号/undefined）。此前缺名的调用以 "no such export" 抛出且 promise 永不结算，正是端到端挂起的根因。
- 主脚本事件投递接通：Runtime::Start 注册 caller 时填 `dispatch`（HostWindow）与 `deliver`（DeliverHostWindowEvent），事件从 HostService 既有投递路径落到宿主线程；事件对象与 prevent 由与页面共享的 `BuiltinEventArgs`/`BuiltinPreventClose` 生成（prevent 的 data 仍是字值编码的请求 id），回调异常捕获，结束后跑微任务检查点。`Stop` 经 `UnregisterContext` 同步 drop 全部订阅，函数在 isolate 存活期释放，不悬垂。
- 参数读取器（WindowIdArg/IntArg/BoolArg/EventMaskOf）、矩形值、prevent 回调与事件对象构造上移为 plugin_context 的共享函数（页面与主脚本共用一份），测试 118 全绿。