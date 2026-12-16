# 0901 Windows 窗口与 DirectComposition

目标包: embed
目标文件: ./embed/platform/win/window_win.h, ./embed/platform/win/window_win.cc, ./embed/BUILD.gn
前置依赖: 0203, 0503

## 一、闭环目标

Windows（x64 / arm64）上客户端拥有自己的顶层窗口：`web0::NativeWindow` 的 Windows 实现用 `views::Widget` 承载页面视图，HWND 由 `DesktopWindowTreeHostWin` 与 `HWNDMessageHandler` 管，渲染经 DirectComposition 上屏；无边框、透明、置顶、不进任务栏、穿透与移动按 P13 的能力表逐项放行或拒绝。

## 二、核心设计与规范要求

1. 平台层实现 P13 已落地的接口：`embed/platform/native_window.h` 的 `web0::NativeWindow`、`PlatformWindowCapabilities()`、`OpenExternal()`（`ShellExecuteW`）与 `HandleUnhandledKey()`。调用点已存在：`embed/client/window.cc:207` 建窗口，`embed/client/window_mgr.cc:116` 读能力表，`embed/client/security.cc:154` 与 `embed/client/window.cc:559` 各调后两个。客户端只持有 `NativeWindow`，不碰裸 `HWND`，也没有外部窗口宿主。
2. 选文件与装配：`embed/BUILD.gn` 的 `web0_client` 现在只有 `if (is_mac)`，本卡加 `if (is_win) sources += [ "platform/win/window_win.h", "platform/win/window_win.cc" ]`；`//ui/views` 等依赖与 views 的 `ViewsDelegate`/`WMState`/`display::Screen` 装配来自 0801 的 `if (is_linux || is_win)` 分支与 `embed/platform/views_bootstrap.{h,cc}`，本卡直接用，不重写一份。文件末尾的 `group("web0")` 占位由 0903 换成 `executable("web0")`。
3. 挂载原语：Aura 的 `gfx::NativeView` 是 `WebContentsViewAura` 自己建的 `aura::Window`（`content/browser/web_contents/web_contents_view_aura.cc:971`、`:1056`），所以实现先建 `views::Widget`，再用 `views::NativeViewHost` 把它接进内容区；`views::WebView` 走的是同一条路（`ui/views/controls/webview/webview.cc:601-623`）。窗口样板是 content_shell 的 views 委托（Linux 与 Windows 共用一份，`shell_use_toolkit_views` 下编入，`content/shell/BUILD.gn:46`）：建 `views::Widget` 并 `Init`（`content/shell/browser/shell_platform_delegate_views.cc:372-381`），挂内容与 `Show`（`:404`、`:413`）；客户端是顶层窗口，不是子 HWND。
4. 窗口行为：`WM_SIZE`、焦点、最小化恢复、全屏与 DPI 换算都在 `views::DesktopWindowTreeHostWin`（`ui/views/widget/desktop_aura/desktop_window_tree_host_win.h:51`）与 `HWNDMessageHandler` 里完成，客户端不做像素换算；形态映射按 P13 第 5 条——无边框用 `TYPE_WINDOW_FRAMELESS`，透明用 `WindowOpacity`（`ui/views/widget/widget.h:253`、`:264`），圆角用 `InitParams::rounded_corners`（`widget.h:403-413`，Win11 经 `DwmSetWindowAttribute(DWMWA_WINDOW_CORNER_PREFERENCE)` 生效，`ui/views/win/hwnd_message_handler.cc:2128-2133`；Win10 无效），穿透用 `WS_EX_TRANSPARENT | WS_EX_LAYERED`。`widget.h:368` 写明 Windows 上可缩放窗口不能透明：透明时把 `resizable` 关掉，能力表照实说。能力表：`multi_window`、`frameless`、`transparent`、`on_top`、`skip_taskbar`、`ignore_mouse`、`move`、`show_hide`、`live_shape` 为真，`forward_mouse`（第一版不做低级鼠标钩子）、`drag`、`tray` 为假（托盘归 1305 的移植卡）。
5. 渲染：Dawn 在 Windows 的默认后端是 D3D11（`gpu/command_buffer/service/dawn_context_provider.cc:533-534`）；合成走 DirectComposition，`dcomp.dll` 运行期经 `GetModuleHandle` 取已加载模块的句柄，取不到就记 ERROR 并停用 DirectComposition（`ui/gl/direct_composition_support.cc:731`；161 曾用 `LoadSystemLibrary` 从 System32 显式加载。160 上重核），上屏经 `DCompPresenter`（`ui/gl/dcomp_presenter.h:43`）。Graphite 的编译与运行期开关归 0503；0503 未落地时按上游默认（Ganesh）出图，不把强制 Graphite 写进本卡验收。
6. 消息循环是 `//content` 自己的 UI 泵（0202），客户端不换泵；进程内的 GPU 线程在 Windows 上跑自己的 UI 类型消息泵，与本泵互不干扰（0202 第 3 条）。
7. 命令行：首次在 Windows 上编 `embed/client/config.cc` 的 `IS_WIN` 分支（`:25`、`:153`、`:172`、`:385` 的 `GetCommandLineW`/`WideToUTF8`/`/name` 前缀），0203 记的「这条分支还没有编过」由本卡结案；`main.cc` 的 macOS 分支不动。

## 三、测试

- Windows 11 x64：出帧、拖动缩放（`WM_SIZE`）、焦点切换、高帧率滚动。
- 形态：普通、无边框、透明（同时确认 `resizable` 被关）、置顶、不进任务栏、穿透；切换后窗口重建正确，动画期间无残影。
- Windows 10 同跑一遍：`rounded_corners` 无效、DComp 能力差异以 `direct_composition_support.cc` 的运行期检测为准，记结论。
- arm64：编通并冒烟（出帧、输入、退出）。

## 四、相对参考路径

- `./embed/platform/native_window.h`
- `./embed/platform/views_bootstrap.h`
- `./embed/client/window.cc:207`
- `./embed/client/window_mgr.cc:116`
- `./embed/client/security.cc:154`
- `./embed/client/window.cc:559`
- `./engine/src/content/shell/BUILD.gn:46`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:372-381`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:404`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:413`
- `./engine/src/content/browser/web_contents/web_contents_view_aura.cc:971`
- `./engine/src/content/browser/web_contents/web_contents_view_aura.cc:1056`
- `./engine/src/ui/views/controls/webview/webview.cc:601-623`
- `./engine/src/ui/views/widget/desktop_aura/desktop_window_tree_host_win.h:51`
- `./engine/src/ui/views/widget/widget.h:253`
- `./engine/src/ui/views/widget/widget.h:264`
- `./engine/src/ui/views/widget/widget.h:368`
- `./engine/src/ui/views/widget/widget.h:403-413`
- `./engine/src/ui/views/win/hwnd_message_handler.cc:2128-2133`
- `./engine/src/gpu/command_buffer/service/dawn_context_provider.cc:533-534`
- `./engine/src/ui/gl/direct_composition_support.cc:731`
- `./engine/src/ui/gl/dcomp_presenter.h:43`
- `./embed/client/config.cc:385`

## 五、验收标准与执行命令

- 本机（macOS）没有 A 段：`gn gen` 到 Windows 目标要 `WINDOWSSDKDIR`（实测 `build/win/visual_studio_version.gni` 报 `KeyError`），只能在 Windows 主机上编。
- Windows 主机：`bun script/build.js --features preset-full,jit`（x64）后 `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 编通；arm64 同一条命令编通并冒烟。
- 人工：DirectComposition 渲染、窗口重排、六种形态、焦点与动画全过；Windows 10 的差异结论回填本卡。

### 甄别记录（2026-12-12）

- 分类 **B**：Windows 窗口与 DirectComposition 只在 Windows 主机上能编能跑；本机 `gn gen` 到 `target_os="win"` 就停在缺 `WINDOWSSDKDIR`（实测），没有 A 段。
- 前提核对：卡面按「客户端只持有 `views::Widget`、`SetContents` 挂内容」写，与已落地的 P13 不符——现在是 `NativeWindow` + `PlatformWindowCapabilities()`，窗口簿记在 `window_mgr`，`embed/platform/win/` 还不存在，属本卡新建。
- 前提核对：卡面把圆角写成「经 DirectComposition 完成」，实际是 `InitParams::rounded_corners`（`widget.h:403-413`）在 Win11 上设 `DWMWA_WINDOW_CORNER_PREFERENCE`（`hwnd_message_handler.cc:2128-2133`），Win10 不生效；`widget.h:368` 还写明可缩放窗口不能透明，透明时必须关 `resizable`。两处已按源码改写，并把「Windows 10 降级路径先核实」改成明确结论。
- 前提核对：0203 记的 `config.cc` Windows 分支「还没有编过」仍然是事实，本卡第一次 Windows 构建就把它编过，已写进第 7 条。
- 修订：目标文件补 `embed/BUILD.gn`；删掉「客户端不碰 HWND」之外的 `SetContents`/`views::WebView` 直接接线写法；views 的进程级装配改为复用 0801 的 `views_bootstrap`，不重复一份；Graphite 不写进验收。
- 顺序：先写 `window_win.{h,cc}` 与 GN 分支，在 Windows 主机上编过并出帧；再逐项过形态与 DPI/IME（0902）；arm64 与打包在 0903。
