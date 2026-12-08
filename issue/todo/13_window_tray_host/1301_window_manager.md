# 1301 内核窗口管理器与多线程模型

目标包: embed
目标文件: ./embed/client/window_mgr.h, ./embed/client/window_mgr.cc
前置依赖: 0203, 0204

## 一、闭环目标

客户端内核在 UI 线程维护统一的窗口管理器：集中负责多窗口创建、关闭、边界与形态切换、生命周期事件派发、平台能力查询，以及接管 `window.open` / `DraggableRegionsChanged`，并实证单进程多线程下的渲染线程共享模型。窗口分应用窗口与网页窗口两类，每个窗口随自身保存类别与能力集合，管理器的每个操作先过调用者身份与策略（1602）。

## 二、核心设计与规范要求

1. 单进程多线程下的窗口管理职责：
   - 窗口管理器运行并独占状态于 Chromium Browser UI 线程，管理全部 `WindowInstance`（`window_id`、`views::Widget`、`WebContents` 与模式标记）。
   - 所有窗口共享同一个 `BrowserContext` 与单个进程内渲染宿主，确保 `RenderProcessHost::GetCount()` 始终为 1，维持 0202 的安全退出顺序。
2. 明确并核实渲染线程并发模型：UI、IO、GPU 与渲染器分别位于独立线程，但所有窗口的页面 JS 与 Blink 布局共用同一条 `Chrome_InProcRendererThread`（仅 Worker 各自持有独立线程与 isolate）。需在测试中实证一个窗口的死循环会阻塞另一窗口脚本，并在文档（`issue/index.md` 第八节）明确指引将重活放 Worker 或 Rust `spawn_blocking`。
3. `WebContentsDelegate` 全套窗口钩子接管（`./engine/src/content/public/browser/web_contents_delegate.h`）：
   - `AddNewContents`（`:205`）、`IsWebContentsCreationOverridden`（`:410`）、`CreateCustomWebContents`（`:427`）、`WebContentsCreated`（`:441`）、`ActivateContents`（`:215`）、`CloseContents`（`:240`）、`SetContentsBounds`（`:244`）、`GetIsAlwaysOnTopPopup`（`:546`）、`GetWindowShowState`（`:563`）、`GetWindowBoundsInScreen`（`:827`）。
   - Additional Windowing Controls：`CanUseWindowingControls`（`:551`）、`MinimizeFromWebAPI`、`MaximizeFromWebAPI`、`RestoreFromWebAPI`、`SetResizableFromWebAPI`（`:555` 起），在无桌面窗口控键的 Android/iOS 上返回 `false`。
   - 无边框拖拽区域：`DraggableRegionsChanged`（`:903`），并在页面启用拖拽支持时调用 `WebContents::SetSupportsDraggableRegions(true)`（`./engine/src/content/public/browser/web_contents.h:1805`）。
4. Linux 与 Windows 上，窗口形态开关映射至 `views::Widget::InitParams`（`./engine/src/ui/views/widget/widget.h`）：
   - `TYPE_WINDOW`（带边框）与 `TYPE_WINDOW_FRAMELESS`（无装饰，`:243`）；
   - `WindowOpacity::kTranslucent`（透明背景，`:265`）；
   - `accept_events`（鼠标穿透开关，`:373`）；
   - `z_order` 与 `SetZOrderLevel`（置顶控制，`:385`、`:1002`）。
   - 注：`force_show_in_taskbar` 在本版上游已被移除（`:234` 注释），不进任务栏/Dock 交给 1304 平台原生实现。

   以上是 Linux 与 Windows 的映射。macOS 的窗口宿主是 `NSWindow`（总纲第八节第 33 条），同一组开关落到 style mask、`setOpaque:`、`setLevel:` 与 `setIgnoresMouseEvents:`，由 `NativeWindow` 的 mac 实现解释。管理器只认开关，不认平台。
5. 平台能力表位图：窗口管理器在运行期导出当前平台支持的能力集合（多窗口、无边框、透明背景、置顶、不进任务栏/Dock、鼠标穿透、程序化拖拽、系统托盘）。插件请求不支持的能力时立即返回明确错误码与平台说明，绝不静默降级。
6. 窗口事件订阅与安全回收：移动、缩放、焦点、关闭事件由 UI 线程派发给注册的监听器，携带目标 `window_id` 与代际号；监听器取消或原上下文销毁后，迟到事件安全丢弃。
7. 窗口的类别与能力随窗口保存：`WindowInstance` 记 `trust`（`app` 或 `web`）与能力集合。管理器的每个操作都先经一个判定入口，参数是调用者身份、操作与目标窗口，通过了才碰原生窗口。调用者身份由 1302 从 `PluginContext` 带进来，词表与规则在 1602；本卡只定义入口与字段，并给它接一个临时实现（主脚本全放行，其余全拒绝），让本卡的用例能独立跑通。网页窗口创建时强制带装饰、不透明、不置顶、不穿透、进任务栏。
8. 事件源头带序号与最新状态：管理器派发窗口事件时带 `window_id`、代际号与一份状态快照（位置、尺寸、最小化与否）。1605 的合并靠它做到每个窗口每类事件至多一条在途，本卡只保证快照是 UI 线程上的真值。
9. `window.open` 与 `target=_blank` 的接管集中到一个出口：`IsWebContentsCreationOverridden`（`:410`）与 `ContentBrowserClient::CanCreateWindow`（`./engine/src/content/public/browser/content_browser_client.h:1298`）。默认行为是 http(s) 交给系统浏览器，其余拒绝，去向规则在 1602。顶层导航不在这里，走 1602 的 `NavigationThrottle`。

## 三、测试

- 打开两个窗口 A/B，验证 `RenderProcessHost::GetCount() == 1` 且共享 `BrowserContext`；在窗口 A 执行短忙等并记录窗口 B 定时器漂移，确认单渲染线程特性。
- 通过窗口管理器连续创建并关闭 50 个窗口，退出客户端时按 0202 顺序先销毁全部 `WebContents` 再 `Shutdown()`，无断言失败或内存泄漏。
- 请求当前平台明确不支持的标记组合时，返回拒绝错误码而非忽略参数。
- 创建网页窗口时请求透明或置顶，在创建处被拒绝。
- 用页面上下文的调用者身份发起越权操作（操作别的窗口），在管理器入口被拒，原生窗口没有被碰。

## 四、相对参考路径

- `./engine/src/content/public/browser/web_contents_delegate.h:205`
- `./engine/src/content/public/browser/web_contents_delegate.h:551`
- `./engine/src/content/public/browser/web_contents_delegate.h:903`
- `./engine/src/content/public/browser/web_contents_delegate.h:410`
- `./engine/src/content/public/browser/content_browser_client.h:1298`
- `./engine/src/content/public/browser/web_contents.h:1805`
- `./engine/src/ui/views/widget/widget.h:243`
- `./engine/src/ui/views/widget/widget.h:1002`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 构建通过，上述多窗口与生命周期测试全绿。
