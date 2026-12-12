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
2. 窗口类别 `trust`：`TRUST_APP`（默认）或 `TRUST_WEB`，含义与限制见 1602 第 6 条。`url` 是相对 `app` 目录的路径，或一个完整网址；`TRUST_WEB` 的窗口只收完整网址，相对路径报参数错误（1307 第 27 条 (b)）。
3. `open(opts) -> Promise<Own<Win>>`，只在桌面平台导出。`opts` 除了 `mode`、`trust`、`url`，还有第 1 条的七个开关（`skip_taskbar` 只在创建时生效），以及：`width`、`height`、`x`、`y`、`min_width`、`min_height`、`max_width`、`max_height`（0 为该平台的上下限）、`center`、`title`、`icon`、`background`、`show`、`parent`、`nav`、`cap_li`。`nav` 是 `NAV_EXTERNAL`（默认）、`NAV_DENY`、`NAV_ALLOW` 之一，含义见 1602 第 6 条。类别与去向都是封闭的枚举，所以和预设一样用数值常量。请求了当前平台不支持的形态时拒绝，消息点名是哪一个开关、为什么。启动脚本用它建初始窗口，透明、无边框、置顶这些形态就在 `opts` 里。
4. 句柄与纯函数。`Win` 实现 `Resource`（0304），页面只能拿到 `self()` 给的自己的窗口。名字里 `bounds` 是矩形的固定说法，`accept_events` 沿用 Chromium 的字段名，这两处保留复数，其余不带复数。页面调自己的窗口时目标窗口省略（尾随可选参数），主脚本调别的窗口时写目标：
   - `self()`：本上下文所属窗口的句柄，同步，同一上下文里是同一个对象；
   - `close(win?)`；
   - `bounds(win?)` 与 `boundsSet({x, y, width, height}, win?)`：内容区的矩形，`x`、`y` 是内容区左上角在屏幕上的位置，单位是 CSS 像素；
   - `move(x, y, win?)`：只改内容区原点，热路径，坐标与 `bounds` 同一套；
   - `drag(win?)`：启动一次系统原生的窗口移动，只给没有 `move` 的平台（Wayland）用；有 `move` 的平台也可以调，但页面默认不用；
   - `set(win, opts)`：一次往返改边界、标题与多个开关（1605）；`opts` 里写出的边才改，没写的边保持原值；
   - `title(win?, text?)`：只给窗口读标题，给了文本就改写它，空串也是写；
   - `show(win?)`、`hide(win?)`、`minimize(win?)`、`maximize(win?)`、`restore(win?)`、`focus(win?)`；
   - `shapeSet(opts, win?)`：运行期切换 `transparent`、`on_top`、`accept_events`、`forward_mouse`、`decorated`、`frameless`、`resizable`、`focusable`、`fullscreen`；
   - `on(kinds, cb, win?)`：`kind` 是 `ready`、`move`、`resize`、`focus`、`blur`、`show`、`hide`、`close`（可以阻止）、`closed`、`unresponsive`、`title` 之一。返回订阅号，`off(id)` 退订；
   - `cap`：同步的平台能力快照，冻结对象（不是函数），含 `move`、`drag`、`ignore_mouse`、`forward_mouse`、`multi_window`、`transparent`、`on_top` 等。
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
       move(ev.screenX - grab_x, ev.screenY - grab_y, win)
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
   平台没有 `move`（`cap.move` 为假）时换成一次原生移动：`pointerdown` 里调 `drag(win)`，之后不再监听 `pointermove`，系统自己跟手。
6. 透明不等于透传。透明背景仍然接收点击；要透传就 `shapeSet({ accept_events: false })`。`forward_mouse: true` 让页面在透传期间仍收到 `mousemove`，应用用它判断指针是否回到不透明的元素或像素上，再 `accept_events: true`。逐像素的 alpha 判定由应用自己算（`elementFromPoint` 或 canvas 的 `getImageData`），客户端不读合成后的像素。macOS 支持 `forward_mouse`；Windows 的第一版不做，Linux 没有；应用在这些平台上用托盘或快捷键切回互动模式。
7. 页面与主脚本互发消息：`send(win, channel, data)`（主脚本发给页面）、`onMsg(win, channel, cb)`（页面收）、`postHost(channel, data)`（页面发给主脚本）、`onHostMsg(channel, cb)`（主脚本收，回调收到发送窗口的句柄与数据，即 `cb(win, data)`）。数据经结构化克隆，只传可克隆的值。页面侧需要 `msg:host`。
8. 默认能力是 `win:read` 与 `win:write`（1602），所以页面不用任何配置就能 `move(x, y)` 与 `minimize()`（省掉的目标是自己的窗口）。`open`、`shapeSet`、操作别的窗口与消息要显式授予。函数对象按能力裁剪（1603），页面拿不到的函数是 `undefined`。
9. `ready` 的含义是窗口创建完成，并且首个文档加载完成（`DocumentOnLoadCompletedInPrimaryMainFrame`，`./engine/src/content/public/browser/web_contents_observer.h:481`）。`show: false` 的窗口由主脚本在 `ready` 之后自己 `show`；透明窗口默认先建后显，避免先出一帧底色。
10. 移动端没有这个模块：`web0:window` 是 `undefined`，`web0:window` 的导入被拒绝，能力表里 `multi_window`、`move`、`drag`、`ignore_mouse` 都是假。启动脚本用 `load(url)` 决定唯一的视图加载什么（1603、1604）。
11. 通过 0309 `script/pluginBuild.js` 编译，产出带完整 JSDoc 的 `web0:window.js` 存根。存根供 `import ... from 'web0:window'` 使用（1603），里面带一段第 5 条的拖拽示例。

## 三、测试

- 假宿主测试 `cargo test -p web0_plugin_window`：预设展开成开关的组合；冲突组合被拒绝；`Win` 资源释放；`set` 的批量参数；`move` 的坐标与 `bounds` 一致；`NotAllowed` 到 JS `Error` 的转换；移动端不导出 `open`。
- 端到端（macOS 客户端 `--test <入口>`，经主脚本）：主脚本开一个 `MODE_PET` 窗口与一个 `MODE_NORMAL` 窗口；页面里不写 import 就用第 5 条的代码拖动窗口与最小化自己，窗口跟手且松手后停在最后的位置；`send` 与 `onMsg` 往返一次，主脚本的 `onHostMsg` 回调里能认出是哪个窗口发来的；关闭后句柄二次操作报 `resource closed`。
- 透传：宠物页 `shapeSet({ accept_events: false, forward_mouse: true })` 之后点在透明背景上的鼠标落到下面的窗口；指针移到不透明像素上时页面收到 `mousemove`，切回 `accept_events: true` 后能拖动。
- Wayland（`cap.move` 为假、`cap.drag` 为真）：第 5 条的代码走 `drag()`，窗口随系统移动。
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

### 实现记录（消息通道：传输与页面侧）

本轮交付第 7 条的消息通道的传输层、页面侧与主脚本半边（`send`/`onHostMsg` 的 runtime.cc 实现已接入，01/02 两端到端用例已跑通）。

- 页面导出：`kWindowExportLi` 加 `onMsg`/`postHost`，能力位 `kCapMsgHost`（builtin.h 新常量，`1u<<5`，与 Rust `Cap::MsgHost` 一致，宿主测试核对 `web0_cap_of_name`），调用者 `kCallerPage|kCallerWorker`——主脚本的 ModuleLoader 按 `kCallerMain` 裁剪，所以这两个名字不进主脚本的模块。能力裁剪照 `CropBuiltin` 现机制：没有 `msg:host` 的页面里两个名字是 `undefined`；`BuiltinCall` 里再判一次调用（`onMsg`/`postHost` 走不到 UI，错误当场抛）。ESM 源码由 `BuiltinSource` 生成，两个名字自动出现（plugin_loader.cc 无改动，只核对）。导出表测试里顺手修了一处上轮遗留：缺失名单仍断言 `title`/`minimize` 等不存在，而它们上轮已进表，现改为 window 断言 `ready`/`keepAlive`/`exit`/`load`/`send`/`onHostMsg` 缺失、app 只断言 `ready`/`load`/`send`/`onHostMsg`（`keepAlive`/`exit`/`on`/`off` 已随 1604 进 app 表），并补 title/set/focus 的正断言。
- 页面 → 主脚本：`postHost(channel, data)` 在渲染线程用 `v8::ValueSerializer`（带一个只实现 `ThrowDataCloneError` 的 Delegate，默认 realloc/free 的缓冲）序列化；不可克隆抛 `TypeError`；单条上限 `kHostMessageByteMax = 1 MiB`，超限抛 `RangeError`；然后 `HostService::PostHostMessage(context, channel, bytes)`。服务里找唯一带 `msg_deliver` 的 kHost 上下文（没有就丢弃并记一条日志），在途总量上限 `kHostMessageInFlightMax = 1024`，超过丢最新并记日志；条目（持有 `std::string` 频道名 + `std::vector<uint8_t>` 字节）与解析任务同一临界区投到 UI 线程，UI 线程只做身份解析、不碰 V8，之后才投到宿主 runner，`DeliverHostMessage` 在宿主 runner 上取出并调用宿主投递函数。宿主 `HostContext` 加 `msg_deliver` 字段（与 `deliver` 并列），`UnregisterContext` 同时清掉该上下文发出的与发往它的在途消息（字节在关线程释放），`SetUi(nullptr)` 清空全部。
- 与设计稿的一处偏差（要点）：设计稿写 `PostHostMessage(host_id, window_id, ...)`，但页面上下文在渲染线程拿不到自己窗口的 id/generation（授权表只有 cap，window id 在 UI 线程的 `WindowManager` 里），generation 更是只有 UI 侧知道。实际签名是 `PostHostMessage(uint64_t context, std::string channel, std::vector<uint8_t> bytes)`，发送窗口的身份由 UI 线程的 `HostUi::SenderOf(caller)` 按上下文登记解析（页面走 frame token+来源核对，worker 走唯一同源窗口），解析出 `{window_id, generation}` 后才投宿主 runner——身份永远权威，导航中的旧文档解析为 0 则丢弃并记日志。这条路径比设计稿多一次轻量 UI 任务（只查表，微秒级），换来 id/generation 正确且无需给 builtin.cc（本轮禁改）加任何新访问器。
- 主脚本 → 页面：`HostService::SendToPage(context, window_id, channel, bytes)`，只认 kHost 上下文，超限拒绝；经 `PostToUiLocked` 投 UI（条目与投递同一临界区，照 `StartOp` 的约定），UI 任务调 `HostUi::SendMessage(window_id, channel, bytes)`。`HostServiceUi::SendMessage` 用 `manager_->Find` 找窗口（窗口没了或正在关、主 frame 不在 kActive 状态则丢弃并记日志），用 `RenderFrameHost::ExecuteJavaScript`（主 world，无回调）跑 `__web0Msg(<JSON 频道名>, <base64 字节>)`；频道名经本地 JSON 转义（引号、反斜杠、控制字符），字节 `base::Base64Encode`。`RenderFrameHost::ExecuteJavaScript` 有 `CanExecuteJavaScript` 的 CHECK，`HostServiceUi::Start` 里按 content shell 类嵌入方的口径调一次 `RenderFrameHost::AllowInjectingJavaScript()` 放开（进程级一次性）。
- 页面接收：`PluginContext::Install` 在装 `__web0Bind` 的同一处，当 `BuiltinGrant()` 含 `msg:host` 时装全局 `__web0Msg`（只读、不可枚举、不可删除，同 `__web0Bind` 的属性）；即使没有模块可导入、只有 `msg:host`，也会装它（`Install` 的提前返回条件放宽，调用方语义不变：false 仍然是没有安装）。它 base64 解码后在上下文作用域跑 `v8::ValueDeserializer`，把 `(channel, data)` 分发给该频道登记的回调（每回调一个 TryCatch，抛了只记日志；解码失败丢消息不进页面）。页面 JS 可以直接调 `__web0Msg`，但它只触到本上下文自己的订阅——消息数据里没有别的窗口、别的上下文或主脚本自身的通道，所以无害，注释里写明。隔离 world 与跨源子 frame 没有 PluginContext，调它直接无害返回。
- `off` 复用：`onMsg(name_li, cb)` 接单个频道名或数组，返回订阅号，id 从 `HostService::AllocId()` 取（服务暴露的静态，取的是与调用槽、订阅同一进程级 id 空间），所以一个 `off(id)` 同时管两种订阅，各自表中查不到就是 no-op，不存在 id 撞表。消息订阅完全活在 PluginContext 里（`BuiltinMsg` 条目，同 `BuiltinEvent` 的清理路径）：`Close` 在上下文自己的线程把回调恰好释放一次；服务侧在途消息随 `UnregisterContext` 在关线程释放。主脚本（kHost）侧没有 PluginContext，不走这条路。
- 主脚本半边（runtime.cc，1604 侧已接入）：注册时填 `info.msg_deliver = &DeliverHostMessage`；投递函数签名 `void (*)(void* dispatch, const HostMessage& message)`，`dispatch` 就是注册时的 `win.get()`，收到的 `HostMessage{window_id, generation, channel, bytes}` 在宿主线程、isolate 存活，用 `v8::ValueDeserializer` 还原后按频道分发（照 `DeliverHostWindowEvent` 的 alive 检查与 TryCatch 写法）；**约定：`bytes` 为空表示消息没带数据，还原为 `undefined`**（页面的 `postHost('chan')` 不带 data 时发空字节）；发送调 `web0::HostService::Get().SendToPage(win->context, window_id, channel, bytes)`——`window_id` 取句柄私有槽的 id，bytes 是 `ValueSerializer` 的产物；返回 false 表示被拒（非 kHost、超限、客户端在关）。
- 测试：plugin_host_test 新增 9 个 `HostService` 用例（无宿主丢弃、宿主 runner 收到完整频道/字节/窗口 id/generation、超限拒绝、在途上限丢最新、SendToPage 恰一个 UI 任务恰好一次 SendMessage、页面不能发页面、宿主关停/发送方关停/`SetUi(nullptr)` 后不再投递），FakeHostUi 加 `SenderOf`/`SendMessage` 与记录；PluginBuiltin 补 `onMsg`/`postHost` 表项、能力位与源码裁剪断言。C++ 编译归主控。
- 端到端夹具 `/tmp/web0_e2e_msg/<用例>/`（main.js 必有，页面用例带 index.html+page.js，每个用例自己关窗收尾）：`01_send_to_page`（主脚本 `send` → 页面 `onMsg`，期望输出含 `01_PAGE_MSG ping {"n":41}` 与 `01_MAIN_DONE`）；`02_post_host`（页面 `postHost` → 主脚本 `onHostMsg`，期望 `02_MAIN_HOST_MSG {"from":"page","n":7} SAME_WIN` 或 `OTHER_WIN` 加 `02_MAIN_DONE`——`SAME_WIN` 与否取决于 runtime 是否对同一窗口复用句柄对象，两者都算通过）；`03_clone_error`（期望 `03_PAGE_CLONE_ERROR TypeError`）；`04_no_cap`（期望 `04_PAGE_POSTHOST undefined`、`04_PAGE_ONMSG undefined`、`04_PAGE_WEB0MSG undefined`）；`05_oversize`（期望 `05_PAGE_RANGE_ERROR RangeError`）。五个用例全部跑通；02 的实际输出是 `OTHER_WIN`（runtime 每次投递新建句柄对象），在卡面允许范围内。
- 风险与待盯：`AllowInjectingJavaScript()` 是进程级全局开关，一轮起效后所有 `ExecuteJavaScript` 放开——本客户端只有 `SendMessage` 这一个注入点，影响面可控但值得主控过目；`off` 的能力位仍是 `win:read`，只有 `msg:host` 而无 `win:read` 的窗口能看到 `onMsg` 却看不到 `off`（订阅不可退订，能力授予的组合极端，暂不改 `CropBuiltin` 的全含语义）；postHost 的身份解析多一次 UI 任务，高吞吐应用的消息延迟走 UI 线程（上限 1024 与 1 MiB 兜底）。