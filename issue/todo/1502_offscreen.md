# 1502 离屏渲染 `offscreen`：不上屏出帧与截图

目标包: embed
目标文件: ./embed/client/config.h, ./embed/client/config.cc, ./embed/client/window.h, ./embed/client/window.cc, ./embed/client/capture.h, ./embed/client/capture.cc, ./embed/platform/native_window.h, ./embed/platform/mac/window_mac.mm, ./embed/BUILD.gn
前置依赖: 0203

## 一、闭环目标

`web0 main.js --offscreen --size=1280x800 --screenshot=out.png` 从头到尾不出现窗口：启动脚本打开窗口、页面加载完成、第一帧读回成功，写 PNG 后按 1604 的顺序退出。只带 `--offscreen` 时客户端在后台持续出帧，供 1504 截图、输入与比对。`offscreen` 是 Core 特性，默认关。

## 二、核心设计与规范要求

1. macOS 不打补丁。`//content` 的视图层本来就认「没有窗口」：`RenderWidgetHostViewMac::IsHeadless()` 的定义就是视图不在任何 `NSWindow` 里，上游 headless 靠它在 mac 上出图。做法是 `WebContents` 照常创建，原生视图不进窗口，把视图尺寸设成目标尺寸，`WasShown()` 之后渲染器照常提交帧。上了屏却不在可见空间里的窗口会被系统当遮挡，Chromium 节流到不出帧，截到空白；离屏形态不靠窗口可见性，`WasShown()` 由客户端给。
2. 取像素两条路：客户端自己取走 `RenderWidgetHostView::CopyFromSurface`（只开 `offscreen` 也能截图）；带 `devtools` 时 1504 用 `Page.captureScreenshot`，客户端不加代码。`capture.cc` 负责第一条：等 `CopyFromSurface` 返回 `base::expected` 成功，拿 bitmap，用 `gfx::PNGCodec` 编码写文件。
3. `--screenshot[=<文件>]`：启动脚本打开窗口后，等主 frame `DocumentOnLoadCompletedInPrimaryMainFrame`（`window.cc` 已是 `WebContentsObserver`，钩子在 `embed/client/window.h:254` 声明；`DidFinishLoad` 不是 `WebContentsObserver` 的钩子，2026-12-13 第二轮甄别改正），再等第一帧读回成功，写 PNG，关窗口，走 1604 的退出顺序，退出码 0。超时默认 10 秒，`--timeout=<毫秒>` 可改；超时把原因写到标准错误，退出码非 0。文件默认 `screenshot.png`。
4. 尺寸：`--size=<宽>x<高>` 是启动脚本没写 `open({width,height})` 时的默认值；脚本显式写的宽高优先。离屏窗口也进窗口管理器与计数，最后一个关掉主循环才返回；不建 `NSWindow`，所以不进 Dock、任务栏或窗口循环。
5. 平台接口：`NativeWindowOptions` 增加 `offscreen`；`NativeWindow::Create` 在 macOS 上返回一个不进窗口的实现（持有视图、设置 frame、`WasShown`/`WasHidden` 语义照常），窗口管理器按 `--offscreen` 选它。Linux 走 `--ozone-platform=headless`，在 0803 的平台层接；Windows 的离屏形态在 0903 接。本卡只做 macOS。
6. 开关登记在 `config.h`/`config.cc`（1501 的同一处，不是 `switch.h`）：`--offscreen`、`--size`、`--screenshot`、`--timeout`。没有 `offscreen` 特性的构建不认这一族，`--offscreen` 报未知开关并非零退出，不悄悄当普通窗口打开。
7. `offscreen` 已在 `script/lib/featureTable.js` 里（Core，负责卡 1502），`web0_offscreen` 已进 `web0_flag.gni`，本卡不再改特性表；只把 `WEB0_OFFSCREEN` 的 `#if` 接到 `config.cc` 与 `capture.cc`。
8. 截图路径不经过剪贴板、不弹文件对话框；PNG 直接写文件。写失败（目录不存在、无权限）报路径与 errno，退出码非 0。

## 三、测试

- macOS：对一个有 CSS 动画与输入框的启动脚本出图，PNG 尺寸等于目标尺寸；同一页面用系统 Chrome 以同尺寸、同缩放比截图，像素差在容差内。进程运行期间用 `CGWindowListCopyWindowInfo` 按应用名列窗口，列不到 web0 的窗口（不用 AppleScript，避免辅助功能权限）。
- 连跑 3 次没有残留进程，每次退出码 0；开两个离屏窗口、关掉第一个时日志是 `web0: a window closed, 1 render process host alive, 1 window(s) left`，全关之后是 `web0: the last window is gone, 0 render process host left`。
- 页面加载失败（页面文件不存在）：`--screenshot` 在超时前以非零退出码结束，标准错误写明原因；入口不是启动脚本时，`config.cc` 的既有检查报「is not a startup script」。
- 没有 `offscreen` 的构建：`--offscreen` 报未知开关并非零退出。
- 关掉特性后重编一次，确认 `WEB0_OFFSCREEN` 为 0 时 `capture.cc` 与开关分支都不在产物里（`nm` 无 `CapturePng` 一类符号）。

## 四、相对参考路径

- ./engine/src/content/browser/renderer_host/render_widget_host_view_mac.mm
- ./engine/src/content/browser/web_contents/web_contents_view_mac.mm
- ./engine/src/content/public/browser/render_widget_host_view.h
- ./engine/src/headless/lib/browser/headless_web_contents_impl.cc
- ./embed/platform/native_window.h
- ./embed/client/window.cc

## 五、验收标准与执行命令

- `bun script/build.js --features preset-full,jit,offscreen` 出一个客户端（全量构建，按小时计）。
- 第三节的命令全过；`bun tool/featureMatrixCheck.js` 零错误。
- 不带 `offscreen` 的 `preset-full,jit` 构建对同一命令报未知开关，退出码非 0。

### 甄别记录（2026-12-12）

- 分类 **C**：要加离屏窗口形态、截图取帧与 `--screenshot` 流程，必须重编客户端才能验收；不是纯脚本或 Rust 包。
- 前提核对：`embed/client/switch.h`/`switch.cc` 不存在，开关在 `config.h`/`config.cc`，目标文件已改；`embed/client/capture.h`/`capture.cc` 不存在，属本卡新增（`cap.h`/`cap.cc` 是能力词表，不是截图，别混）；`offscreen` 已在 `featureTable.js`（Core、1502）与 `web0_flag.gni`，原来「特性表加一行」的步骤已过期，删掉；客户端入口现在是启动脚本，命令行写 `web0 <页面>` 会被 `config.cc` 的 `IsScriptText` 拒绝，验收命令已改成 `web0 main.js`；`--size` 与启动脚本 `open` 宽高的优先级原先没定，现在写明「脚本优先，`--size` 是默认值」；退出顺序引用从 0202 改成 1604。
- 依赖现状：0203 已归档，可开工；1501 未完成，`--offscreen` 一族要加在它同一处 `config.cc`，建议 1501 先落；1504 未完成，`--screenshot` 的消费方还没写，但本卡可以独立验收。
- 修订：目标文件换成 `config.h/cc`、补 `capture.h/cc`；删掉特性表步骤；把 Linux/Windows 的离屏接入留给 0803/0903；补 PNG 编码、超时、写失败与关特性后的符号检查；验收写成三条可执行命令。
- 顺序：先做 `config.cc` 的开关与 `NativeWindowOptions::offscreen`，再做 mac 的离屏窗口与 `capture.cc`，最后接 `--screenshot` 的等待/超时/退出；1501 的 `devtools` 与 1502 的 `offscreen` 都改 `browser_main_parts`，两个卡不要并行改同一段。
- **甄别补记（2026-12-13 第二轮）**：全卡事实核过，挂点全部命中（`IsHeadless()` 定义 `render_widget_host_view_mac.mm:2864-2866`、`window_create.cc:168` → `window.cc:233` 的 `NativeWindow::Create`、`web0_offscreen`/`WEB0_OFFSCREEN` 已在 gni、`repack`/`bundle_data` 条件已在 `embed/BUILD.gn`）。两处修订：卡面第 3 条的加载完成钩子由 `DidFinishLoad` 改为 `DocumentOnLoadCompletedInPrimaryMainFrame`（`window.h:254`）；1501 先行落 `config.cc` 开关解析的排序建议维持。验收需带 `offscreen` 特性一次全量重编，小时级，排 1501 之后。
