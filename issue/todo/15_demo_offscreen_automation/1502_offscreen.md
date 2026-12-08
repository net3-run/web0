# 1502 离屏渲染 `offscreen`：不上屏出帧与截图

目标包: embed
目标文件: ./embed/client/switch.h, ./embed/client/switch.cc, ./embed/client/window.h, ./embed/client/window.cc, ./embed/client/capture.h, ./embed/client/capture.cc, ./embed/platform/native_window.h, ./embed/platform/mac/window_mac.mm, ./embed/BUILD.gn, ./script/lib/featureTable.js
前置依赖: 0203

## 一、闭环目标

`web0 <页面> --offscreen --size=1280x800 --screenshot=out.png` 从头到尾不出现窗口：加载完成后把画面写成 PNG 就退出。只带 `--offscreen` 时客户端一直在后台出帧，供 1504 截图、输入与比对基准图。`offscreen` 是可选特性，机制是 Core，默认关。

## 二、核心设计与规范要求

1. macOS 不打补丁。`//content` 的视图层本来就认「没有窗口」这一形态：`RenderWidgetHostViewMac::IsHeadless()` 的定义就是「视图不在任何 `NSWindow` 里」，上游的 headless 靠它在 mac 上出图，没有窗口时它把视图的 frame 当作屏幕信息发给渲染器。做法是 `WebContents` 照常创建，原生视图不进窗口，把视图的尺寸设成目标尺寸，`WasShown()` 之后渲染器照常提交帧。0202 实测的对照：上了屏却不在可见空间里的窗口，被系统当作遮挡，Chromium 节流到不出帧，截到的是空白；离屏形态不靠窗口的可见性，`WasShown()` 由客户端自己给。
2. 取像素有两条路，各有用处：客户端自己取用 `RenderWidgetHostView::CopyFromSurface`，只开 `offscreen` 也能截图；带 `devtools` 时 1504 用 `Page.captureScreenshot`，由协议客户端取帧，客户端不加代码。
3. `--screenshot[=<文件>]`：等主框架 `DidFinishLoad`，再等第一帧读回成功，写 PNG，关窗口，按 0202 的顺序退出，退出码 0。超时（默认 10 秒，`--timeout=<毫秒>` 可改）把原因写到标准错误，退出码非 0。文件默认是 `screenshot.png`。
4. 离屏窗口进 Dock、任务栏或窗口循环都算错：macOS 上压根不建 `NSWindow`。退出逻辑不变：离屏窗口也计入 0202 的窗口计数，最后一个关掉主循环才返回。
5. 平台层的接口定下来，各平台分别实现：`NativeWindow` 多一个离屏形态，窗口管理器（1301）按 `--offscreen` 选它。Linux 走 `--ozone-platform=headless`，在 0803 的平台层里接；Windows 的离屏形态在 0903 里核实后接入。本卡只做 macOS。
6. 开关登记在 1501 的 `switch.cc`：`--offscreen`、`--size=<宽>x<高>`、`--screenshot[=<文件>]`、`--timeout=<毫秒>`。没有 `offscreen` 特性的构建不认这一族开关，`--offscreen` 被当作未知参数报错退出，不悄悄当普通窗口打开。
7. 特性表加一行 `offscreen`（Core，负责卡 1502），`web0_offscreen` 进 buildflag；它不进预设。

## 三、测试

- macOS：对一个有 CSS 动画与输入框的页面出图，PNG 的尺寸等于 `--size`；同一页面用系统 Chrome 以同尺寸、同缩放比截图，像素差在容差内。进程运行期间用 CGWindowList 按应用名列窗口，列不到 web0 的窗口（不靠 AppleScript 的界面脚本，它要辅助功能权限）。
- 连跑 3 次没有残留进程，每次退出码 0；开两个离屏窗口、关掉第一个时，日志是 `a window closed, 1 render process host alive, 1 window(s) left`，全关之后是 `the last window is gone, 0 render process host left`，与 0202 相同。
- 页面加载失败（文件不存在）：`--screenshot` 在超时前以非零退出码结束，标准错误写明原因。
- 没有 `offscreen` 的构建：`--offscreen` 报未知开关。

## 四、相对参考路径

- ./engine/src/content/browser/renderer_host/render_widget_host_view_mac.mm
- ./engine/src/content/browser/web_contents/web_contents_view_mac.mm
- ./engine/src/content/public/browser/render_widget_host_view.h
- ./engine/src/headless/lib/browser/headless_web_contents_impl.cc

## 五、验收标准与执行命令

- `bun script/build.js --features preset-full,jit,offscreen` 出客户端，第三节的命令通过；`bun tool/featureMatrixCheck.js` 零错误。
