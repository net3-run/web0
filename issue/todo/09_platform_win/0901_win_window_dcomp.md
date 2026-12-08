# 0901 Windows 窗口与 DirectComposition

目标包: embed
目标文件: ./embed/platform/win/window_win.h, ./embed/platform/win/window_win.cc
前置依赖: 0203, 0503

## 一、闭环目标

Windows（x64 / arm64）上客户端拥有自己的顶层窗口：`views::Widget` 承载 `WebContentsView`，渲染走 DirectComposition 加 Dawn D3D11（0503 强制 Graphite）零拷贝上屏；透明与圆角按 `WindowOpacity` 分档验证。

## 二、核心设计与规范要求

1. 窗口样板是 content_shell 的 views 平台委托（Linux 与 Windows 共用一份，`shell_use_toolkit_views` 下编入）：`CreatePlatformWindow` 建 `views::Widget` 并 `Init`（`shell_platform_delegate_views.cc:372-381`），`SetContents` 把 `WebContents` 装进 `views::WebView`（`:404`）并显示（`:413`）。客户端是顶层窗口，不是子 HWND：窗口由 `views::DesktopWindowTreeHostWin` 创建并管理（`desktop_window_tree_host_win.h:51`），客户端只持有 `views::Widget`，不碰裸 HWND，也没有外部窗口宿主。
2. 渲染：进程内 GPU 线程上 Graphite 走 Dawn D3D11，Windows 默认后端就是 D3D11（`dawn_context_provider.cc:513`、`dawn_context_provider.cc:533-534`）；合成走 DirectComposition，`dcomp.dll` 运行期从 System32 加载（`direct_composition_support.cc:730`），上屏经 `DCompPresenter`（`dcomp_presenter.h:43`）。
3. 透明与圆角：按 `views::Widget::InitParams::WindowOpacity` 分档验证（`widget.h:254`）：`kOpaque` 起步（`widget.h:261`）；`kTranslucent`（`widget.h:265`）验证整窗透明与圆角窗口，圆角裁剪经 DirectComposition 完成，动画期间无残影。
4. 窗口行为：`WM_SIZE`、`SetFocus`、最小化恢复与全屏切换都在 `DesktopWindowTreeHostWin` 与 `HWNDMessageHandler` 内完成，客户端不做像素换算、不另写窗口尺寸同步；多窗口每个 `WebContents` 一个窗口，共享单 host（0202 的退出顺序前提）。
5. 消息循环是 Chromium 自己的 UI 泵（0202），客户端不换泵、不唤醒外部循环；单进程 GPU 线程在 Windows 上用 UI 类型的消息泵，与本泵互不干扰（0202 第 3 条）。

## 三、测试

- Windows 11 上：DirectComposition 渲染、拖动缩放（`WM_SIZE`）、焦点切换、高帧率动画。
- `kOpaque` 与 `kTranslucent` 两档：透明、圆角、动画期间无残影；两档之间切换后重建窗口正确。
- Windows 10 上同跑一遍：DComp 能力差异以 `direct_composition_support.cc` 的能力检测为准，降级路径先核实。

## 四、相对参考路径

- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:372-381`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:404`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:413`
- `./engine/src/ui/views/widget/desktop_aura/desktop_window_tree_host_win.h:51`
- `./engine/src/ui/views/widget/widget.h:254`
- `./engine/src/ui/views/widget/widget.h:261`
- `./engine/src/ui/views/widget/widget.h:265`
- `./engine/src/gpu/command_buffer/service/dawn_context_provider.cc:513`
- `./engine/src/gpu/command_buffer/service/dawn_context_provider.cc:533-534`
- `./engine/src/ui/gl/direct_composition_support.cc:730`
- `./engine/src/ui/gl/dcomp_presenter.h:43`

## 五、验收标准与执行命令

- `bun script/build.js --features preset-full,jit`（x64）编通：`engine/src/third_party/ninja/ninja -C engine/out/<build_key> blink_webview:blink_client`；arm64 编通并冒烟。
- DirectComposition 渲染、窗口重排、透明两档、焦点与动画测试全过。
