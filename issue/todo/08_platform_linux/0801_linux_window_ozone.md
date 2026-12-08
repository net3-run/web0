# 0801 Linux 窗口与 Ozone 平台

目标包: embed, script
目标文件: ./embed/platform/linux/window_linux.h, ./embed/platform/linux/window_linux.cc, ./script/lib/baseGn.js
前置依赖: 0203, 0503

## 一、闭环目标

Linux（x86_64 / arm64）上客户端拥有自己的顶层窗口：`views::Widget` 承载 `WebContentsView`，Ozone 平台 X11 默认，Wayland 会话起步经 XWayland；渲染走 dmabuf 加 Dawn Vulkan（0503 强制 Graphite），无 Vulkan 的虚拟机用 `software-gpu` 兜底出图。

## 二、核心设计与规范要求

1. 窗口样板是 content_shell 的 views 平台委托（Linux 与 Windows 共用一份，`shell_use_toolkit_views` 下编入）：`ShellView` 持 `views::WebView`（`shell_platform_delegate_views.cc:83`），`SetWebContents` 把 `WebContents` 装进 `views::WebView`（`shell_platform_delegate_views.cc:108`，`SetWebContents` 在 `:112`）；`CreatePlatformWindow` 建 `views::Widget` 并 `Init`（`shell_platform_delegate_views.cc:372-381`），`SetContents` 挂内容并显示（`shell_platform_delegate_views.cc:404`、`:413`）。`views::WebView` 是承载 `WebContentsView` 的视图（`webview.h:59`，`SetWebContents` 在 `webview.h:103`）。客户端删掉地址栏与按钮，只留内容区；窗口创建、resize 与焦点经 `views::Widget` 与 `DesktopWindowTreeHostLinux`（`desktop_window_tree_host_linux.h:44`）完成，客户端不碰裸 X11 Window。
2. Ozone 平台：上游 161 桌面 Linux 可编的平台是 x11、wayland、drm、headless（cast 仅 CastOS，flatland 仅 Fuchsia，目录见 `ui/ozone/platform/`）。`ozone_platform_x11` 与 `ozone_platform_wayland` 声明在 `ozone.gni:54`、`ozone.gni:57`，`ozone_platform` 在 `ozone.gni:39`；`ozone_auto_platforms` 开启时 `is_linux` 分支默认同时编 x11 与 wayland、默认平台 x11（`ozone.gni:81-84`）。本卡显式写 `ozone_platform_x11 = true`、`ozone_platform_wayland = true`、`ozone_platform = "x11"`，三条进 `script/lib/baseGn.js`，只在目标是 Linux 时输出。运行期覆盖开关是 `--ozone-platform`（`ozone_switches.cc:10`）。X11 默认经 XWayland 覆盖 Wayland 会话；原生 Wayland（`--ozone-platform=wayland`）下窗口创建、`text-input` 输入法与多屏缩放的支持状况先核实，结论记卡评论，本卡验收只覆盖 X11 与 XWayland。
3. 渲染：进程内 GPU 线程上 Graphite 走 Dawn Vulkan，`DawnContextProvider::GetDefaultBackendType` 在 Linux 默认 Vulkan（`dawn_context_provider.cc:513`、`dawn_context_provider.cc:535-536`）；Linux 默认关的 Graphite 由 0503 的运行期开关补上（`gpu_finch_features.cc:401`）。缓冲区共享用 dmabuf：`CreateClientNativePixmapFactoryDmabuf`（`client_native_pixmap_factory_dmabuf.cc:134`）。
4. 兜底：无 Vulkan 的虚拟机加 `software-gpu` 特性构建，SwiftShader 经 Dawn Vulkan 路径出图——ANGLE 实现为 SwiftShader 时 Dawn 默认 Vulkan 后端（`dawn_context_provider.cc:530-531`），验证同一窗口与合成路径。
5. HiDPI 与缩放：DIP 换算在 Ozone 与 `DesktopWindowTreeHostLinux` 内完成，客户端只同步 bounds 与焦点，不另写缩放同步；跨屏与缩放比例变化的验证见第三节。

## 三、测试

- X11 会话与 Wayland 会话（经 XWayland）分别启动客户端，各跑硬件与 `software-gpu` 两档：画面渲染、resize、HiDPI 清晰度、中文输入法（经 GTK 输入法模块，见 0802）。
- 原生 Wayland 试跑 `--ozone-platform=wayland`：窗口能否创建、能否出帧、IME 与缩放表现，逐项记录（先核实项，结论进卡评论）。
- 跨缩放比例双屏拖拽与改缩放后的重绘。

## 四、相对参考路径

- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:83`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:108`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:112`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:372`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:381`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:404`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:413`
- `./engine/src/ui/views/controls/webview/webview.h:59`
- `./engine/src/ui/views/controls/webview/webview.h:103`
- `./engine/src/ui/views/widget/desktop_aura/desktop_window_tree_host_linux.h:44`
- `./engine/src/build/config/ozone.gni:39`
- `./engine/src/build/config/ozone.gni:54`
- `./engine/src/build/config/ozone.gni:57`
- `./engine/src/build/config/ozone.gni:81-84`
- `./engine/src/ui/ozone/public/ozone_switches.cc:10`
- `./engine/src/gpu/command_buffer/service/dawn_context_provider.cc:513`
- `./engine/src/gpu/command_buffer/service/dawn_context_provider.cc:535-536`
- `./engine/src/gpu/command_buffer/service/dawn_context_provider.cc:530-531`
- `./engine/src/gpu/config/gpu_finch_features.cc:401`
- `./engine/src/ui/gfx/linux/client_native_pixmap_factory_dmabuf.cc:134`

## 五、验收标准与执行命令

- `bun script/build.js --features preset-minimal` 产出的 `engine/out/<build_key>/args.gn` 含 `ozone_platform_x11 = true`、`ozone_platform_wayland = true`、`ozone_platform = "x11"`；`engine/src/third_party/ninja/ninja -C engine/out/<build_key> blink_webview:blink_client` 编通。
- X11 与 XWayland 下渲染、resize、HiDPI 全部通过，无黑屏或撕裂；原生 Wayland 与 `software-gpu` 兜底的结论记入本卡评论。
