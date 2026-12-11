# 1301 内核窗口管理器与多线程模型

目标包: embed
目标文件: ./embed/client/window_mgr.h, ./embed/client/window_mgr.cc
前置依赖: 0203, 0204

## 一、闭环目标

客户端内核在 UI 线程维护统一的窗口管理器：集中负责多窗口创建、关闭、边界与形态切换、程序化移动、生命周期事件派发、平台能力查询，以及接管 `window.open`，并实证单进程多线程下的渲染线程共享模型。窗口分应用窗口与网页窗口两类，每个窗口随自身保存类别与能力集合，管理器的每个操作先过调用者身份与策略（1602）。拖拽不在原生侧：页面用 pointer 事件算位置，管理器只提供设置内容区原点的原语，并对同一个窗口的移动写入做合并。

## 二、核心设计与规范要求

1. 单进程多线程下的窗口管理职责：
   - 窗口管理器运行并独占状态于 Chromium Browser UI 线程，管理全部 `WindowInstance`（`window_id`、`views::Widget`、`WebContents` 与模式标记）。
   - 所有窗口共享同一个 `BrowserContext` 与单个进程内渲染宿主，确保 `RenderProcessHost::GetCount()` 始终为 1，维持 0202 的安全退出顺序。
2. 明确并核实渲染线程并发模型：UI、IO、GPU 与渲染器分别位于独立线程，但所有窗口的页面 JS 与 Blink 布局共用同一条 `Chrome_InProcRendererThread`（仅 Worker 各自持有独立线程与 isolate）。需在测试中实证一个窗口的死循环会阻塞另一窗口脚本，并在文档（`issue/index.md` 第八节）明确指引将重活放 Worker 或 Rust `spawn_blocking`。
3. `WebContentsDelegate` 全套窗口钩子接管（`./engine/src/content/public/browser/web_contents_delegate.h`）：
   - `AddNewContents`（`:205`）、`IsWebContentsCreationOverridden`（`:410`）、`CreateCustomWebContents`（`:427`）、`WebContentsCreated`（`:441`）、`ActivateContents`（`:215`）、`CloseContents`（`:240`）、`SetContentsBounds`（`:244`）、`GetIsAlwaysOnTopPopup`（`:546`）、`GetWindowShowState`（`:563`）、`GetWindowBoundsInScreen`（`:827`）。
   - Additional Windowing Controls：`CanUseWindowingControls`（`:551`）、`MinimizeFromWebAPI`、`MaximizeFromWebAPI`、`RestoreFromWebAPI`、`SetResizableFromWebAPI`（`:555` 起），在无桌面窗口控键的 Android/iOS 上返回 `false`。
   - 不做 `DraggableRegionsChanged`（`:903`）与 `SetSupportsDraggableRegions`：拖拽由页面 pointer 事件加 `move` 完成，平台侧不维护可拖拽区域（总纲第十节第 5 小节）。
4. 程序化移动：管理器提供 `MoveTo(window_id, gfx::Point)`，坐标是内容区左上角在屏幕上的位置，单位是 DIP，与 PointerEvent 的 `screenX - clientX` 一致。它经 `NativeWindow` 的平台实现落到原生窗口；同一个窗口排队中的移动只留最后一条，UI 线程执行时取最新值。Wayland 与移动端没有绝对定位，能力表里 `move` 为假，调用被拒绝。
   同一个窗口还有两个平台原语：`StartDrag(window_id)` 启动一次系统原生的窗口移动，给没有 `move` 的 Wayland 用；`SetIgnoreMouse(window_id, ignore, forward)` 让整个窗口透传鼠标，`forward` 只在平台支持时生效。两者都在 UI 线程执行，都先过能力判定。
5. Linux 与 Windows 上，窗口形态开关映射至 `views::Widget::InitParams`（`./engine/src/ui/views/widget/widget.h`）：
   - `TYPE_WINDOW`（带边框）与 `TYPE_WINDOW_FRAMELESS`（无装饰，`:243`）；
   - `WindowOpacity::kTranslucent`（透明背景，`:265`）；
   - `accept_events`（鼠标穿透开关，`:373`）；
   - `z_order` 与 `SetZOrderLevel`（置顶控制，`:385`、`:1002`）。
   - 注：`force_show_in_taskbar` 在本版上游已被移除（`:234` 注释），不进任务栏/Dock 交给 1304 平台原生实现。

   以上是 Linux 与 Windows 的映射。macOS 的窗口宿主是 `NSWindow`（总纲第八节第 33 条），同一组开关落到 style mask、`setOpaque:`、`setLevel:` 与 `setIgnoresMouseEvents:`，由 `NativeWindow` 的 mac 实现解释。管理器只认开关，不认平台。
6. 平台能力表位图：窗口管理器在运行期导出当前平台支持的能力集合（多窗口、无边框、透明背景、置顶、不进任务栏/Dock、鼠标穿透、鼠标转发的 forward、程序化移动、原生拖拽、系统托盘）。插件请求不支持的能力时立即返回明确错误码与平台说明，绝不静默降级。
7. 窗口事件订阅与安全回收：移动、缩放、焦点、关闭事件由 UI 线程派发给注册的监听器，携带目标 `window_id` 与代际号；监听器取消或原上下文销毁后，迟到事件安全丢弃。
8. 窗口的类别与能力随窗口保存：`WindowInstance` 记 `trust`（`app` 或 `web`）与能力集合。管理器的每个操作都先经一个判定入口，参数是调用者身份、操作与目标窗口，通过了才碰原生窗口。调用者身份由 1302 从 `PluginContext` 带进来，词表与规则在 1602；本卡只定义入口与字段，并给它接一个临时实现（主脚本全放行，其余全拒绝），让本卡的用例能独立跑通。网页窗口创建时强制带装饰、不透明、不置顶、不穿透、进任务栏。
9. 事件源头带序号与最新状态：管理器派发窗口事件时带 `window_id`、代际号与一份状态快照（位置、尺寸、最小化与否）。1605 的合并靠它做到每个窗口每类事件至多一条在途，本卡只保证快照是 UI 线程上的真值。
10. `window.open` 与 `target=_blank` 的接管集中到一个出口：`IsWebContentsCreationOverridden`（`:410`）与 `ContentBrowserClient::CanCreateWindow`（`./engine/src/content/public/browser/content_browser_client.h:1298`）。默认行为是 http(s) 交给系统浏览器，其余拒绝，去向规则在 1602。顶层导航不在这里，走 1602 的 `NavigationThrottle`。

## 三、测试

- 打开两个窗口 A/B，验证 `RenderProcessHost::GetCount() == 1` 且共享 `BrowserContext`；在窗口 A 执行短忙等并记录窗口 B 定时器漂移，确认单渲染线程特性。已跑：两个页面经本地 HTTP 服务打开，A 忙等 800 ms，B 的 20 ms 定时器最大漂移约 980 ms，关闭日志里的 `render process host alive` 始终是 1。
- 通过窗口管理器连续创建并关闭 50 个窗口，退出客户端时按 0202 顺序先销毁全部 `WebContents` 再 `Shutdown()`，无断言失败或内存泄漏。已跑：50 个位置参数各开一个窗口，页面自己关闭，日志出现 50 次 `a window closed`，最后 `0 render process host left`，退出码 0。
- 请求当前平台明确不支持的标记组合时，返回拒绝错误码而非忽略参数。
- 创建网页窗口时请求透明或置顶，在创建处被拒绝。
- 程序化移动：连发 1000 次同一个窗口的 `MoveTo`，UI 线程只执行一次，窗口落在最后一次的坐标；坐标以内容区原点为准，带标题栏的窗口扣掉内容区的偏移。
- 透传：`SetIgnoreMouse(id, true, false)` 之后点在窗口上的鼠标事件落到下面的窗口；`SetIgnoreMouse(id, false, false)` 之后回来。能力表里 `ignore_mouse` 与平台事实一致。
- 原生拖拽：在 `move` 为假的平台上 `StartDrag(id)` 启动一次系统移动，用户松手后结束；`move` 为真的平台上这个原语也可以有，但页面默认不用它。
- 用页面上下文的调用者身份发起越权操作（操作别的窗口），在管理器入口被拒，原生窗口没有被碰。

## 四、相对参考路径

- `./engine/src/content/public/browser/web_contents_delegate.h:205`
- `./engine/src/content/public/browser/web_contents_delegate.h:551`
- `./engine/src/content/public/browser/web_contents_delegate.h:410`
- `./engine/src/content/public/browser/content_browser_client.h:1298`
- `./engine/src/ui/views/widget/widget.h:243`
- `./engine/src/ui/views/widget/widget.h:1002`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 构建通过，上述多窗口与生命周期测试全绿。

实现与遗留：

- 新文件 `embed/client/window_mgr.h/.cc`：`WindowManager` 拥有全部 `Window`，分配 id 与 generation，`CloseAll`、按 id 查、移动写入按窗口合并、`SetIgnoreMouse`/`StartDrag` 先过能力表，`Allow` 是调用者身份与操作的唯一入口（当前主脚本全放行、页面全拒绝）。
- `Window` 记录 id、generation、trust 与 `on_top`，关闭与窗口事件回给管理器；`window.open` 与 `target=_blank` 集中到 `CreateCustomWebContents`：http(s) 交给系统浏览器，其余拒绝，返回 `null`。网页窗口由管理器强制成带装饰、不透明、不置顶、不穿透。
- `NativeWindow` 增加内容区/窗口边界、`MoveTo`、`SetIgnoreMouse`、`StartDrag`、最小化/最大化/还原、可缩放、置顶、状态与事件；macOS 的实现落在 `window_mac.mm`，能力表 `PlatformWindowCapabilities()` 在同一个文件。
- 已验证：三窗口与 50 窗口的创建/关闭、单渲染线程阻塞、`window.open` 拒绝；`./test.sh`、`clippy`、`gn check`。
- 遗留：`MoveTo`/`SetIgnoreMouse`/`StartDrag` 还没有 JS 入口，端到端要等 1302 的宿主服务与 1303 的 `web0:window`；Windows/Linux/移动端的实现在 1304 与各平台卡。窗口事件已经派发到管理器，订阅者在 1302。
