# 1304 跨平台窗口形态与程序化移动

目标包: embed
目标文件: ./embed/platform/mac/window_style_mac.mm, ./embed/platform/win/window_style_win.cc, ./embed/platform/linux/window_style_linux.cc, ./embed/platform/native_window.h
前置依赖: 0801, 0901, 1301

## 一、闭环目标

按五平台真实系统机制补全无边框、透明背景、置顶、不进任务栏/Dock、鼠标穿透与**程序化移动**的原生适配，核实各平台边界限制并精确接入 1301 的平台能力表。拖拽不在原生侧：页面用 pointer 事件算位置，调 `move`，平台层只实现「把内容区原点设到屏幕上的某个 CSS 像素位置」。

## 二、核心设计与规范要求

1. 移动原语：`NativeWindow::MoveTo(gfx::Point)`，参数是内容区左上角在屏幕上的位置，单位是 DIP（与页面看到的 CSS 像素同一套）。平台层负责内容区到窗口 frame 的偏移换算；调用在 UI 线程上执行，1301 已经对同一个窗口的请求做了合并。五个平台：
   - macOS：`[NSWindow setFrameOrigin:]` 用 `contentRectForFrameRect:` 的逆换算；屏幕原点是左下，窗口 frame 的原点要按 `screen.height - y - height` 翻一次。
   - Windows：`SetWindowPos` 用物理像素，按窗口所在显示器的 `device_scale_factor` 从 DIP 换算；`SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE`。
   - Linux X11：`gfx::X11Window::SetBounds` / `XMoveWindow`，屏幕坐标就是像素乘缩放；没有合成器不影响移动。
   - Linux Wayland：客户端不能设顶层窗口的绝对位置，`MoveTo` 返回 `NOT_SUPPORTED`，能力表里 `move` 为假。不做 `xdg_toplevel.move` 的近似。
   - Android 与 iOS：单视图铺满宿主，没有窗口位置可设，能力表里 `move` 为假。
   另有 `StartDrag`：Wayland 走平台窗口的 `xdg_toplevel.move`（Chromium 的 Wayland window 记着最近的输入 serial），X11 走 `_NET_WM_MOVERESIZE`，Windows 走 `WM_NCLBUTTONDOWN` 加 `HTCAPTION`，macOS 不需要（`move` 可用）。它是一次性的系统移动，结束由系统决定。
2. 鼠标透传：`NativeWindow::SetIgnoreMouse(ignore, forward)`。
   - macOS：`[window setIgnoresMouseEvents:ignore]`；`forward` 用 `setAcceptsMouseMovedEvents:YES`，透传期间页面仍收到 `mousemove`。
   - Windows：`WS_EX_TRANSPARENT | WS_EX_LAYERED`；`forward` 要一个 `WH_MOUSE_LL` 低级鼠标钩子（Electron 的做法），第一版不做，能力表里 `forward_mouse` 为假。
   - Linux X11：`SetInputRegion` 设一个 1×1 的输入区，点击全部落到下面的窗口；Wayland：`wl_surface.set_input_region` 同样是一个 1×1 的矩形。两者都没有 `forward`。
   - 键盘不受影响：透传只关鼠标；窗口有焦点时仍然收键盘。
   - 逐像素的 alpha 命中不在这一层：客户端不读合成后的像素，应用用 JS 自己判断。`-webkit-app-region` 与此无关，它只做原生拖拽。
3. macOS 实现（`window_style_mac.mm`）：
   - 无边框与透明：`NSWindowStyleMaskBorderless` 与 `setOpaque:NO`。macOS 的窗口宿主是 `NSWindow`（总纲第八节第 33 条），`views::Widget::InitParams` 的 `TYPE_WINDOW_FRAMELESS` 与 `kTranslucent` 是 Linux 与 Windows 的写法。页面一侧配合 `WebContents::SetPageBaseBackgroundColor(SK_ColorTRANSPARENT)`（`./engine/src/content/public/browser/web_contents.h:690`）与 `RenderWidgetHostView::SetBackgroundColor(SK_ColorTRANSPARENT)`（`./engine/src/content/public/browser/render_widget_host_view.h:183`），以及 `[NSWindow setOpaque:NO]` / `NSColor.clearColor`；
   - 置顶与穿透：`NSFloatingWindowLevel`（或 `Widget::SetZOrderLevel`），`[NSWindow setIgnoresMouseEvents:]` 控制鼠标穿透；
   - 不进 Dock：确认 macOS 的 `NSApplicationActivationPolicyAccessory` 属于进程/应用级开关而非单窗口级，在 `MODE_PET`/`MODE_TOOL` 能力说明与运行逻辑中明确边界。
4. Windows 实现（`window_style_win.cc`）：
   - 无边框与透明：`TYPE_WINDOW_FRAMELESS` + `kTranslucent` + DirectComposition 透明合成；注意 `./engine/src/ui/views/widget/widget.h:365` 注释限制——Windows 上可缩放窗口不能透明，开启透明时强制关闭可缩放标志（或拒绝同时开启可缩放与透明）；
   - 置顶、穿透与不进任务栏：`HWND_TOPMOST`、`WS_EX_TRANSPARENT | WS_EX_LAYERED`、`WS_EX_TOOLWINDOW`；
   - 移动：`SetWindowPos`，按第 1 条的 DIP 换算。
5. Linux 实现（`window_style_linux.cc`）：
   - X11：无边框透明需要合成器检测（无合成器时能力表标注透明不可用并拒返），不进任务栏走 `_NET_WM_STATE_SKIP_TASKBAR`，穿透走 XShape / `XFixesSetWindowShapeRegion` 输入区域，移动走第 1 条；
   - Wayland：核实透明，明确能力表缺项（无法主动设置绝对窗口坐标、不支持全局置顶与全局鼠标穿透），`move` 与置顶按 1301 拒返错误码。
6. Android 与 iOS 边界：在 1001 / 1102 的单视图宿主上仅支持无边框与透明，不支持窗口移动、置顶、穿透与托盘，统一在能力表准确标记为不支持；没有 `web0:window` 模块。
7. 不做可拖拽区域：不接 `WebContents::SetSupportsDraggableRegions`，不接 `WebContentsDelegate::DraggableRegionsChanged`，不实现 `FrameView::NonClientHitTest` 里按区域返回 `HTCAPTION`，也不用 `-webkit-app-region`。`StartDrag` 是应用显式调的一次原生移动，与区域无关。理由见总纲第十节第 9 小节。
8. 边缘缩放仍不在本卡：`boundsSet` 能改尺寸，用户拖动无边框窗口边缘的交互留给需要它的应用单独立卡；Wayland 与移动端同理。

## 三、测试

- macOS 实机验证：透明页面下透出桌面壁纸；页面用 pointer 事件拖动手柄，窗口跟手，松手停在最后位置，UI 线程上每次移动只落一次 `setFrame`；切换穿透后鼠标点穿窗口到达下层窗口。
- 带标题栏的窗口用同一段页面代码拖拽，窗口不跳：`MoveTo` 的坐标是内容区原点，平台层扣掉了标题栏的高度。
- 透传：`SetIgnoreMouse(true, false)` 之后点在窗口上的鼠标落到下面的窗口，键盘仍然进得来；`SetIgnoreMouse(false, false)` 之后回来。macOS 的 `forward` 为真时，透传期间仍能收到 `mousemove`；Linux 与 Windows 的第一版 `forward_mouse` 为假。
- Wayland 会话说 `move` 得到明确拒绝，能力表里 `move` 为假；X11 会话正常。
- Windows 在对应平台流水线验证无边框透明、DIP 换算与穿透；Android/iOS 验证没有 `web0:window`，能力表全假。

## 四、相对参考路径

- `./engine/src/ui/views/widget/widget.h:243`
- `./engine/src/ui/views/widget/widget.h:265`
- `./engine/src/ui/views/widget/widget.h:365`
- `./engine/src/ui/views/widget/widget.h:373`
- `./engine/src/ui/views/widget/widget.h:1002`
- `./engine/src/content/public/browser/web_contents.h:690`
- `./engine/src/content/public/browser/render_widget_host_view.h:183`

## 五、验收标准与执行命令

- macOS、Linux、Windows 构建通过，对应平台形态与移动验证用例全绿。
