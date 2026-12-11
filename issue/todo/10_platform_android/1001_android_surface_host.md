# 1001 Android 视图宿主与单进程客户端

目标包: embed
目标文件: ./embed/platform/android/client_shell.h, ./embed/platform/android/client_shell.cc, ./embed/platform/android/java/Web0Activity.java, ./embed/platform/android/BUILD.gn
前置依赖: 0203, 0503

## 一、闭环目标

Android（`aarch64-v8a` 与 `x86_64`）上以 `shared_library("libclient")` 产出 `libclient.so`，配一个只含一个 Activity 的 Kotlin/Java 外壳，以 content_shell_apk 为骨架在真机与模拟器显示页面。挂载原语是 `ui::WindowAndroid` 加 `ui::ViewAndroid`，渲染面经 SurfaceControl 或 `ANativeWindow` 直连 Viz；单进程多线程配置与桌面一致。

## 二、核心设计与规范要求

1. 骨架取自 content_shell：`content_shell_library("libcontent_shell_content_view")`（`content/shell/android/BUILD.gn:37`）是 `shared_library_with_jni` 的包装；`content_shell_apk`（`:218-227`）声明 `shared_libraries`、jni registration 的 `srcjar_deps` 与 `command_line_flags_file`（`:225`）。本卡自建 `shared_library("libclient")` 与薄壳，不复制 ShellManager、地址栏与多 Activity。
2. 挂载原语：161 已删 `ContentViewCore`。Java 外壳构造 `ui.base.WindowAndroid`（`WindowAndroid.java:336`），native 侧 `WindowAndroid::WindowAndroid(JNIEnv*)`（`window_android.cc:99`）接管；它是 ViewAndroid 树的根（`window_android.h:45-46`）。`RenderWidgetHostViewAndroid` 自持 `mutable ui::ViewAndroid view_`（`render_widget_host_view_android.h:753`），用 `AddChild`（`view_android.h:144`）接进树，触控经 `EventForwarder`（`view_android.h:141`）转发。
3. 渲染面：不走 android_webview 的 DrawFunctor/HWUI 桥，直连 Viz。复用 content 的 `AndroidSurfaceControlCompositor`（继承 `viz::HostDisplayClient`，`android_surface_control_compositor.cc:26-28`）并自己完成 `CompositorImpl` 的接线；SurfaceControl 可用时优先，否则退 `ANativeWindow`，GLES 兜底路径保留。图形栈是 0503 的 Graphite + Dawn，本卡只验 Android 侧出图。
4. 单进程开关与桌面一致（0202）：命令行注入 `switches::kSingleProcess`（`content_switches.cc:649`）并显式调 `RenderProcessHost::SetRunRendererInProcess(true)`（`render_process_host_impl.cc:5281`）；`child_process_launcher_helper_android.cc:79-81` 的 CHECK 保证单进程不进子进程 launcher。渲染器跑在 `Chrome_InProcRendererThread`（`in_process_renderer_thread.cc:30`），GPU 是进程内独立线程（`in_process_gpu_thread.h:21`）。上游把单进程定位为测试模式、Android WebView 产品默认多进程，本产品仍选单进程，无崩溃隔离的风险沿用 0202 的声明。
5. 不引入 `android_webview` 的 glue 层：目标只依赖 `//content`，挂在 `//web0` 下。
6. 应用的入口是启动脚本（1601、1604）：清单 `start` 是 `.js` 时主脚本线程跑它，脚本调 `allow` 声明权限、调 `load(url)` 决定唯一的视图加载什么；`start` 是页面时直接加载它。移动端没有 `web0:window`，没有多窗口、移动、置顶与穿透，能力表里这些全为假。Activity 只有一个，`load` 只是导航同一个 `WebContents`，不新建窗口。

## 三、测试

- `SurfaceView` 承载，SurfaceControl 直连路径与 `ANativeWindow` 兜底路径各出一帧；`adb logcat` 无 CHECK 失败、无子进程启动日志。
- `start: "main.js"` 时脚本调 `load('app://localhost/index.html')` 后视图显示该页；`web0:window` 为 `undefined`；不调 `load` 时停在空白。

## 四、相对参考路径

- `./engine/src/content/shell/android/BUILD.gn:37`
- `./engine/src/content/shell/android/BUILD.gn:218-227`
- `./engine/src/content/shell/android/BUILD.gn:225`
- `./engine/src/ui/android/java/src/org/chromium/ui/base/WindowAndroid.java:336`
- `./engine/src/ui/android/window_android.cc:99`
- `./engine/src/ui/android/window_android.h:46`
- `./engine/src/ui/android/view_android.h:141`
- `./engine/src/ui/android/view_android.h:144`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_android.h:753`
- `./engine/src/content/browser/android/android_surface_control_compositor.cc:26`
- `./engine/src/content/public/common/content_switches.cc:649`
- `./engine/src/content/browser/renderer_host/render_process_host_impl.cc:5281`
- `./engine/src/content/browser/child_process_launcher_helper_android.cc:79-81`
- `./engine/src/content/renderer/in_process_renderer_thread.cc:30`
- `./engine/src/content/gpu/in_process_gpu_thread.h:21`

## 五、验收标准与执行命令

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:libclient` 产出 `libclient.so`，随 1003 的 APK 装进 arm64 真机与 x86_64 模拟器；页面首帧在 SurfaceControl 直连路径上屏，logcat 无断言。
