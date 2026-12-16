# 0801 Linux 窗口与 Ozone 平台

目标包: embed
目标文件: ./embed/platform/linux/window_linux.h, ./embed/platform/linux/window_linux.cc, ./embed/platform/views_bootstrap.h, ./embed/platform/views_bootstrap.cc, ./embed/BUILD.gn
前置依赖: 0203, 0503

## 一、闭环目标

Linux（x86_64 / arm64）上客户端拥有自己的顶层窗口：`web0::NativeWindow` 的 Linux 实现用 `views::Widget` 承载页面视图，Ozone 用上游默认（x11 与 wayland 都编入，默认 x11，Wayland 会话经 XWayland），Dawn 走 Vulkan 出图；窗口形态、移动与穿透按 P13 的能力表逐项放行或拒绝。

## 二、核心设计与规范要求

1. 平台层实现的是 P13 已落地的接口，不是自己造一套窗口：`embed/platform/native_window.h` 的 `web0::NativeWindow`、`PlatformWindowCapabilities()`、`OpenExternal()` 与 `HandleUnhandledKey()`。调用点已经存在——`embed/client/window.cc:207` 用 `contents_->GetNativeView()` 调 `NativeWindow::Create`，`embed/client/window_mgr.cc:116` 读能力表，`embed/client/security.cc:154` 与 `embed/client/window.cc:559` 调后两个，四个符号缺一个就链接不过。
2. 选文件：`embed/BUILD.gn` 的 `source_set("web0_client")` 现在只有 `if (is_mac) sources += [...]`，文件末尾非 mac 走到占位 `group("web0")`。本卡加 `if (is_linux) sources += [ "platform/linux/window_linux.h", "platform/linux/window_linux.cc" ]`，另加一个 `if (is_linux || is_win)` 分支放 `platform/views_bootstrap.{h,cc}` 与 `//ui/views`、`//ui/views/controls/webview`、`//ui/aura`、`//ui/wm`、`//ui/display` 的 `deps`（模板是 `content/shell/BUILD.gn:445-473`，不带 `test_support`）。
3. 挂载原语：Aura 的 `gfx::NativeView` 是 `WebContentsViewAura` 自己建的 `aura::Window`（`content/browser/web_contents/web_contents_view_aura.cc:971` 的 `GetNativeView`，`:1056` 的 `CreateAuraWindow` 在没有 context 时建一个无 parent 的窗口），所以平台实现先建 `views::Widget`，再用 `views::NativeViewHost` 把它 `Attach` 进内容区；`views::WebView` 走的是同一条路（`ui/views/controls/webview/webview.cc:601-623`），不必把 `WebContents` 传进平台层，`NativeWindow::Create` 的签名不动。窗口样板是 content_shell 的 views 委托：建 `views::Widget` 并 `Init`（`content/shell/browser/shell_platform_delegate_views.cc:372-381`），挂内容与 `Show`（`:404`、`:413`）；客户端只留内容区，没有地址栏与按钮。
4. views 的进程级装配：`views::Widget` 要 `views::ViewsDelegate`、`views::WMState` 与 `display::Screen`，content_shell 在 `shell_platform_delegate_views.cc:328-348` 建这三个。`views::ViewsDelegate` 没有纯虚函数（`ui/views/views_delegate.h`），实现一个最小子类即可；`DesktopTestViewsDelegate` 是测试件，不进产品。这一段是 Linux 与 Windows 共用的，放在 `embed/platform/views_bootstrap.{h,cc}`，由本卡在 `embed/client/browser_main_parts.cc` 的 `PreMainMessageLoopRun` 之前调用一次，0901 直接复用。
5. Ozone 平台不用写：`use_ozone = is_linux`（`build/config/ozone.gni:11`）使 `ozone_auto_platforms` 为真，is_linux 分支已经把 x11 与 wayland 都编进来、默认平台 x11（`build/config/ozone.gni:59`、`:81-84`）。`args.gn` 不写 `ozone_platform_x11`、`ozone_platform_wayland`、`ozone_platform`：写了只是把同样的值再写一遍，不改变任何构建输入。运行期覆盖仍是 `--ozone-platform`（`ui/ozone/public/ozone_switches.cc:10`）。能力表按运行期平台给，用 `ui::GetOzonePlatformName()`（`ui/ozone/platform_selection.h:17`）：X11 上 `move`、`skip_taskbar`、`ignore_mouse` 为真；Wayland 上 `move` 为假、`drag` 为真（P13 第 5 条）。
6. 渲染：Dawn 在 Linux 的默认后端是 Vulkan（`gpu/command_buffer/service/dawn_context_provider.cc:535-536`），ANGLE 实现为 SwiftShader 时也走 Vulkan（`:530-531`）；dmabuf 共享沿用上游 `CreateClientNativePixmapFactoryDmabuf`（`ui/gfx/linux/client_native_pixmap_factory_dmabuf.cc:134`）。Graphite 的编译与运行期开关归 0503（`gpu/config/gpu_finch_features.cc:401-407` 里 Linux 默认关），本卡按 0503 落地后的状态验收；0503 未落地时按上游默认（Ganesh）出图，不把强制 Graphite 写进本卡验收。
7. 不成立的两条已删：`software-gpu` 依赖的 `enable_swiftshader` 在桌面被根构建图锁住（0401 第 4 条、0503 第 7 条），设不进 `args.gn`，无 Vulkan 的虚拟机只记结论、不列验收；原生 Wayland 不是「先核实项」而是必测项，结论进卡评论。
8. HiDPI：DIP 换算在 Ozone 与 `DesktopWindowTreeHostLinux` 内完成（`ui/views/widget/desktop_aura/desktop_window_tree_host_linux.h:44`），客户端只同步 bounds 与焦点，不另写缩放同步。

## 三、测试

- X11 会话与 Wayland 会话（经 XWayland）各启动一次：出帧、resize、移动、透明、穿透、多窗口。
- 原生 Wayland 跑 `--ozone-platform=wayland`：窗口能否创建、能否出帧、`move` 是否拒绝、`drag` 是否生效，逐项记录。
- 跨缩放比例双屏：窗口即时换算，内容重绘无错位；改缩放后重绘。
- 无 Vulkan 的虚拟机：只记录 `software-gpu` 能否设进 `args.gn`，不列验收。

## 四、相对参考路径

- `./embed/platform/native_window.h`
- `./embed/platform/views_bootstrap.h`
- `./embed/client/window.cc:207`
- `./embed/client/window_mgr.cc:116`
- `./embed/client/security.cc:154`
- `./embed/client/window.cc:559`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:328-348`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:372-381`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:404`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:413`
- `./engine/src/content/shell/BUILD.gn:445-473`
- `./engine/src/content/browser/web_contents/web_contents_view_aura.cc:971`
- `./engine/src/content/browser/web_contents/web_contents_view_aura.cc:1056`
- `./engine/src/ui/views/controls/webview/webview.cc:601-623`
- `./engine/src/ui/views/controls/webview/webview.h:59`
- `./engine/src/ui/views/views_delegate.h`
- `./engine/src/ui/views/widget/desktop_aura/desktop_window_tree_host_linux.h:44`
- `./engine/src/build/config/ozone.gni:11`
- `./engine/src/build/config/ozone.gni:59`
- `./engine/src/build/config/ozone.gni:81-84`
- `./engine/src/ui/ozone/public/ozone_switches.cc:10`
- `./engine/src/ui/ozone/platform_selection.h:17`
- `./engine/src/gpu/command_buffer/service/dawn_context_provider.cc:530-531`
- `./engine/src/gpu/command_buffer/service/dawn_context_provider.cc:535-536`
- `./engine/src/gpu/config/gpu_finch_features.cc:401-407`
- `./engine/src/ui/gfx/linux/client_native_pixmap_factory_dmabuf.cc:134`

## 五、验收标准与执行命令

- 本机（macOS）能做的只有配置面：`bun script/gnGen.js --target aarch64-unknown-linux-gnu --features preset-full,jit --dry-run --no-cc-wrapper | grep -c ozone` 输出 `0`，即 `args.gn` 不写 ozone 三行；`gn gen` 到 Linux 需要 sysroot（本机 `engine/src` 没有 `build/linux/debian_bullseye_amd64-sysroot`，实测 `gn gen` 停在 `build/config/sysroot.gni:60`），这一步在 Linux 主机上做。
- Linux 主机：`bun script/build.js --features preset-full,jit` 后 `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 编出客户端。
- 人工/CI：X11 与 XWayland 的渲染、resize、HiDPI、移动与穿透全过；原生 Wayland 与 `software-gpu` 的结论记入本卡评论。

### 甄别记录（2026-12-12）

- 分类 **B**：Linux 窗口与 Ozone 只在 Linux 主机上能编能跑；本机只验 `args.gn` 不写 ozone 三行这一条，且 `gn gen` 连 macOS 上的 Linux 目标都过不去（缺 sysroot，实测 `build/config/sysroot.gni:60` 断言）。
- 前提核对：卡面原先按「客户端自己持有 `views::Widget` 并 `SetContents`」写，与已落地的 P13 不符——现在是 `web0::NativeWindow` 接口加 `PlatformWindowCapabilities()`，能力表由 `window_mgr` 读，`Windows/Mac` 各有实现，`embed/platform/linux/` 还不存在，属本卡新建；`embed/BUILD.gn` 只有 `if (is_mac)` 分支与非 mac 的 `group("web0")` 占位，选文件方式就是往 `web0_client` 里加 `if (is_linux)`。
- 前提核对：`ozone_platform_x11`/`ozone_platform_wayland`/`ozone_platform` 三条要求不成立——`use_ozone = is_linux` 让 `ozone_auto_platforms` 为真，x11 与 wayland 已经编入、默认 x11，`script/lib/baseGn.js` 没有也不该加这三行；目标文件里的 `script/lib/baseGn.js` 已删，改为 `embed/BUILD.gn`。
- 前提核对：`software-gpu` 兜底不成立（`enable_swiftshader` 在桌面被根构建图锁住，0401/0503 已记）；Graphite 在 Linux 默认关，强制开启归 0503 的 `embed/client/runtime_flags.cc`，该文件还不存在，所以本卡不把 Graphite 写进验收。
- 修订：接口按 `NativeWindow` 重写；补上 views 的 `ViewsDelegate`/`WMState`/`Screen` 装配，放在 Linux 与 Windows 共用的 `embed/platform/views_bootstrap.{h,cc}`（上游样板在 content_shell 的 views 委托里，客户端一处都没有）；补上 `//ui/views` 等依赖；`Create` 的签名不改成收 `WebContents`，因为 Aura 的 `NativeView` 在 `WebContents` 建立时就存在（`web_contents_view_aura.cc:1056`），`views::NativeViewHost` 能直接接。
- 顺序：先写 `window_linux.{h,cc}` 与 GN 分支，在 Linux 容器里编过一次再进形态与 HiDPI 的人工验收；原生 Wayland 与 `software-gpu` 的结论回填本卡。
