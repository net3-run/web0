# 1301 内核窗口管理器与多线程模型

目标包: embed
目标文件: ./embed/client/window_mgr.h, ./embed/client/window_mgr.cc
前置依赖: 0203, 0204

## 一、闭环目标

客户端内核在 UI 线程维护统一的窗口管理器：集中负责多窗口创建、关闭、边界与模式切换、生命周期事件派发、平台能力查询，以及接管 `window.open` / `DraggableRegionsChanged`，并实证单进程多线程下的渲染线程共享模型。

## 二、核心设计与规范要求

1. 单进程多线程下的窗口管理职责：
   - 窗口管理器运行并独占状态于 Chromium Browser UI 线程，管理全部 `WindowInstance`（`window_id`、`views::Widget`、`WebContents` 与模式标记）。
   - 所有窗口共享同一个 `BrowserContext` 与单个进程内渲染宿主，确保 `RenderProcessHost::GetCount()` 始终为 1，维持 0202 的安全退出顺序。
2. 明确并核实渲染线程并发模型：UI、IO、GPU 与渲染器分别位于独立线程，但所有窗口的页面 JS 与 Blink 布局共用同一条 `Chrome_InProcRendererThread`（仅 Worker 各自持有独立线程与 isolate）。需在测试中实证一个窗口的死循环会阻塞另一窗口脚本，并在文档（`issue/index.md` 第八节）明确指引将重活放 Worker 或 Rust `spawn_blocking`。
3. `WebContentsDelegate` 全套窗口钩子接管（`./engine/src/content/public/browser/web_contents_delegate.h`）：
   - `AddNewContents`（`:205`）、`IsWebContentsCreationOverridden`（`:410`）、`CreateCustomWebContents`（`:427`）、`WebContentsCreated`（`:441`）、`ActivateContents`（`:215`）、`CloseContents`（`:240`）、`SetContentsBounds`（`:244`）、`GetIsAlwaysOnTopPopup`（`:546`）、`GetWindowShowState`（`:563`）、`GetWindowBoundsInScreen`（`:827`）。
   - Additional Windowing Controls：`CanUseWindowingControls`（`:551`）、`MinimizeFromWebAPI`、`MaximizeFromWebAPI`、`RestoreFromWebAPI`、`SetResizableFromWebAPI`（`:555` 起），在无桌面窗口控键的 Android/iOS 上返回 `false`。
   - 无边框拖拽区域：`DraggableRegionsChanged`（`:903`），并在页面启用拖拽支持时调用 `WebContents::SetSupportsDraggableRegions(true)`（`./engine/src/content/public/browser/web_contents.h:1805`）。
4. 窗口形态开关映射至 `views::Widget::InitParams`（`./engine/src/ui/views/widget/widget.h`）：
   - `TYPE_WINDOW`（带边框）与 `TYPE_WINDOW_FRAMELESS`（无装饰，`:243`）；
   - `WindowOpacity::kTranslucent`（透明背景，`:265`）；
   - `accept_events`（鼠标穿透开关，`:373`）；
   - `z_order` 与 `SetZOrderLevel`（置顶控制，`:385`、`:1002`）。
   - 注：`force_show_in_taskbar` 在本版上游已被移除（`:234` 注释），不进任务栏/Dock 交给 1304 平台原生实现。
5. 平台能力表位图：窗口管理器在运行期导出当前平台支持的能力集合（多窗口、无边框、透明背景、置顶、不进任务栏/Dock、鼠标穿透、程序化拖拽、系统托盘）。插件请求不支持的能力时立即返回明确错误码与平台说明，绝不静默降级。
6. 窗口事件订阅与安全回收：移动、缩放、焦点、关闭事件由 UI 线程派发给注册的监听器，携带目标 `window_id` 与代际号；监听器取消或原上下文销毁后，迟到事件安全丢弃。

## 三、测试

- 打开两个窗口 A/B，验证 `RenderProcessHost::GetCount() == 1` 且共享 `BrowserContext`；在窗口 A 执行短忙等并记录窗口 B 定时器漂移，确认单渲染线程特性。
- 通过窗口管理器连续创建并关闭 50 个窗口，退出客户端时按 0202 顺序先销毁全部 `WebContents` 再 `Shutdown()`，无断言失败或内存泄漏。
- 请求当前平台明确不支持的标记组合时，返回拒绝错误码而非忽略参数。

## 四、相对参考路径

- `./engine/src/content/public/browser/web_contents_delegate.h:205`
- `./engine/src/content/public/browser/web_contents_delegate.h:551`
- `./engine/src/content/public/browser/web_contents_delegate.h:903`
- `./engine/src/content/public/browser/web_contents.h:1805`
- `./engine/src/ui/views/widget/widget.h:243`
- `./engine/src/ui/views/widget/widget.h:1002`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 构建通过，上述多窗口与生命周期测试全绿。
