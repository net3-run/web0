# 1304 跨平台窗口形态与无边框拖拽区域

目标包: embed
目标文件: ./embed/platform/mac/window_style_mac.mm, ./embed/platform/win/window_style_win.cc, ./embed/platform/linux/window_style_linux.cc
前置依赖: 0801, 0901, 1301

## 一、闭环目标

按五平台真实系统机制补全无边框、透明背景、置顶、不进任务栏/Dock、鼠标穿透与 `-webkit-app-region` 拖拽区域的原生适配，核实各平台边界限制并精确接入 1301 的平台能力表。

## 二、核心设计与规范要求

1. 双轨拖拽体系（页面标记 + 程序化触发）：
   - CSS `-webkit-app-region: drag` / `no-drag`：开启 `WebContents::SetSupportsDraggableRegions(true)` 后，由 Blink 计算出矩形列表经 `WebContentsDelegate::DraggableRegionsChanged` 交给窗口管理器，再分发到当前平台后端更新窗口可拖拽区域；
   - 程序化触发 `dragStart`：响应页面 `pointerdown` 后调平台原生窗口移动（如 macOS `[NSWindow performWindowDragWithEvent:]`、Windows `WM_NCLBUTTONDOWN + HTCAPTION` / `ReleaseCapture`、Linux `xdg_toplevel_move` / `_NET_WM_MOVERESIZE`），满足自定义手势或像素级透明度命中后才允许拖拽的场景；
   - CSS 拖拽区域只管移动，不管缩放。无边框窗口的边缘缩放是另一套机制：Linux 与 Windows 看 `views::Widget` 自带的边缘缩放；macOS 上无边框的 `NSWindow`，AppKit 不自带，要么自己跟踪边缘改 frame，要么量过体积差之后引入 `//ui/views`（总纲第八节第 33 条）。开工时逐个平台核实并写进这一条。
2. macOS 实现（`window_style_mac.mm`）：
   - 无边框与透明：`NSWindowStyleMaskBorderless` 与 `setOpaque:NO`。macOS 的窗口宿主是 `NSWindow`（总纲第八节第 33 条），`views::Widget::InitParams` 的 `TYPE_WINDOW_FRAMELESS` 与 `kTranslucent` 是 Linux 与 Windows 的写法。页面一侧配合 `WebContents::SetPageBaseBackgroundColor(SK_ColorTRANSPARENT)`（`./engine/src/content/public/browser/web_contents.h:690`）与 `RenderWidgetHostView::SetBackgroundColor(SK_ColorTRANSPARENT)`（`./engine/src/content/public/browser/render_widget_host_view.h:183`），以及 `[NSWindow setOpaque:NO]` / `NSColor.clearColor`；
   - 拖拽区域：核实并适配 `WebContentsViewCocoa` 的 `mouseDownCanMoveWindow`（`./engine/src/content/app_shim_remote_cocoa/web_contents_view_cocoa.mm:123`、`240`）与不可拖拽区域事件穿透，避免阻塞 `no-drag` 按钮点击；
   - 置顶与穿透：`NSFloatingWindowLevel`（或 `Widget::SetZOrderLevel`），`[NSWindow setIgnoresMouseEvents:]` 控制鼠标穿透；
   - 不进 Dock：确认 macOS 的 `NSApplicationActivationPolicyAccessory` 属于进程/应用级开关而非单窗口级，在 `MODE_PET`/`MODE_TOOL` 能力说明与运行逻辑中明确边界。
3. Windows 实现（`window_style_win.cc`）：
   - 无边框与透明：`TYPE_WINDOW_FRAMELESS` + `kTranslucent` + DirectComposition 透明合成；注意 `./engine/src/ui/views/widget/widget.h:365` 注释限制——Windows 上可缩放窗口不能透明，开启透明时强制关闭可缩放标志（或拒绝同时开启可缩放与透明）；
   - 拖拽区域：在 `views::NonClientView` / `FrameView::NonClientHitTest`（`./engine/src/ui/views/window/frame_view.h:94`、`./engine/src/ui/views/window/non_client_view.cc:102`）中根据最新拖拽区域返回 `HTCAPTION` / `HTCLIENT`；
   - 置顶、穿透与不进任务栏：`HWND_TOPMOST`、`WS_EX_TRANSPARENT | WS_EX_LAYERED`、`WS_EX_TOOLWINDOW`。
4. Linux 实现（`window_style_linux.cc`）：
   - X11：无边框透明需要合成器检测（无合成器时能力表标注透明不可用并拒返），拖拽区域走 `FrameView` 命中测试加 `_NET_WM_MOVERESIZE`，不进任务栏走 `_NET_WM_STATE_SKIP_TASKBAR`，穿透走 XShape / `XFixesSetWindowShapeRegion` 输入区域；
   - Wayland：核实透明与 `xdg_toplevel_move` 拖拽，明确能力表缺项（无法主动设置绝对窗口坐标、不支持全局置顶与全局鼠标穿透，调用时按 1301 拒返错误码）。
5. Android 与 iOS 边界：在 1001 / 1102 窗口宿主上仅支持单窗口无边框或受限多 scene，不支持桌面级全局置顶与鼠标穿透，统一在能力表准确标记为不支持。

## 三、测试

- macOS 实机验证：透明页面下透出桌面壁纸，CSS `-webkit-app-region: drag` 区域可拖动窗口，`no-drag` 按钮点击正常；切换穿透后鼠标点穿窗口到达下层窗口；程序化 `dragStart` 可跟随鼠标移动。
- Windows 与 Linux 在对应平台流水线验证无边框透明、拖拽区域命中与 X11/Wayland 能力位图差异。

## 四、相对参考路径

- `./engine/src/ui/views/widget/widget.h:243`
- `./engine/src/ui/views/widget/widget.h:265`
- `./engine/src/ui/views/widget/widget.h:365`
- `./engine/src/ui/views/widget/widget.h:373`
- `./engine/src/ui/views/widget/widget.h:1002`
- `./engine/src/content/public/browser/web_contents.h:690`
- `./engine/src/content/public/browser/web_contents.h:1805`
- `./engine/src/content/public/browser/render_widget_host_view.h:183`
- `./engine/src/content/app_shim_remote_cocoa/web_contents_view_cocoa.mm:123`
- `./engine/src/content/app_shim_remote_cocoa/web_contents_view_cocoa.mm:240`
- `./engine/src/ui/views/window/frame_view.h:94`
- `./engine/src/ui/views/window/non_client_view.cc:102`

## 五、验收标准与执行命令

- macOS、Linux、Windows 构建通过，对应平台形态与拖拽验证用例全绿。
