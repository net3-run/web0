# 1001 Android 视图宿主与单进程客户端

目标包: embed
目标文件: ./embed/platform/android/client_shell.h, ./embed/platform/android/client_shell.cc, ./embed/platform/android/java/Web0Activity.java, ./embed/platform/android/BUILD.gn, ./embed/plugin/builtin.h, ./embed/plugin/builtin.cc, ./embed/plugin/plugin_host_test.cc, ./embed/BUILD.gn
前置依赖: 0203, 0503

## 一、闭环目标

Android（arm64-v8a 与 x86_64）上以 `shared_library("libclient")` 产出 `libclient.so`，配一个只含一个 Activity 的 Java 外壳，以 content_shell_apk 为骨架在真机与模拟器显示页面。挂载原语是 `ui::WindowAndroid` 加 `ui::ViewAndroid`，浏览器侧合成器由客户端建出来接在 `WindowAndroid` 上；单进程多线程配置沿用客户端已有的那两半。

## 二、核心设计与规范要求

1. 骨架与限制：`content_shell_library("libcontent_shell_content_view")`（`content/shell/android/BUILD.gn:37`）是 `shared_library_with_jni` 的包装，`content_shell_apk`（`:218-227`）声明 `shared_libraries`、jni registration 的 `srcjar_deps` 与 `command_line_flags_file`（`:225`）。本卡自建 `shared_library("libclient")` 与薄壳，不复制 ShellManager、地址栏与多 Activity。Android 目标只能在 Linux 主机上 `gn gen`（`build/config/BUILDCONFIG.gn:263` 的 `assert(host_os == "linux")`，2026-12-12 实测），macOS 上一条也跑不了。
2. 挂载原语：161 已删 `ContentViewCore`。Java 外壳构造 `ui.base.WindowAndroid`（`ui/android/java/src/org/chromium/ui/base/WindowAndroid.java:336`），native 侧 `WindowAndroid::WindowAndroid(JNIEnv*)`（`ui/android/window_android.cc:99`）接管；它是 ViewAndroid 树的根（`ui/android/window_android.h:46`）。`RenderWidgetHostViewAndroid` 自持 `mutable ui::ViewAndroid view_`（`content/browser/renderer_host/render_widget_host_view_android.h:753`），触控经 `EventForwarder`（`ui/android/view_android.h:141`）转发。
3. 合成器：客户端实现 `content::CompositorClient` 并调 `content::Compositor::Create(client, window_android)`（`content/public/browser/android/compositor.h`，样板 `chrome/browser/android/compositor/compositor_view.cc:93`），`CompositorImpl` 在构造时把自己 `AttachCompositor` 到 `WindowAndroid`（`content/browser/renderer_host/compositor_impl_android.cc:287`）。SurfaceControl 直连 Viz 在这一层里面，客户端不直接碰 `AndroidSurfaceControlCompositor`：它是 content 内部给 `UnboundedSurfaceWindowAndroid` 与选区放大镜用的（`content/browser/renderer_host/unbounded_surface_window_android.cc:268`、`content/browser/android/selection/magnifier_surface_control.cc:146`）。
4. 平台接口：`embed/client/window.cc` 不分平台，Android 同样要提供 `embed/platform/native_window.h` 的 `web0::NativeWindow`、`PlatformWindowCapabilities()`、`OpenExternal()` 与 `HandleUnhandledKey()`（调用点 `window.cc:207`、`window_mgr.cc:116`、`security.cc:154`、`window.cc:559`）。唯一视图的 `NativeWindow` 里 `MoveTo`/`SetOnTop`/`SetIgnoreMouse`/`StartDrag` 都是空实现，能力表全为假（`multi_window`、`frameless`、`transparent`、`on_top`、`skip_taskbar`、`ignore_mouse`、`forward_mouse`、`move`、`drag`、`tray`、`show_hide`、`live_shape`）；`OpenExternal` 用 `Intent.ACTION_VIEW`，`HandleUnhandledKey` 返回 false。
5. 单进程不用再做：客户端已经在 `embed/client/content_main_delegate.cc:74-95` 两半都做了——`BasicStartupComplete` 追加 `switches::kSingleProcess`，`PreSandboxStartup` 调 `RenderProcessHost::SetRunRendererInProcess(true)`。本卡只验 `child_process_launcher_helper_android.cc:79-81` 的 CHECK 不触发、渲染器在 `Chrome_InProcRendererThread`（`content/renderer/in_process_renderer_thread.cc:30`）上、GPU 是进程内独立线程（`content/gpu/in_process_gpu_thread.h:21`）。上游把单进程定位为测试模式、Android WebView 产品默认多进程，本产品仍选单进程，无崩溃隔离的风险沿用 0202 的声明。
6. 移动端的 `load` 是本卡要补的（现在不存在）：`web0:app` 的导出表 `kAppExportLi` 里没有 `load`（`embed/plugin/builtin.cc:113-130`，`plugin_host_test.cc:2048-2053` 还在断言它不存在），而移动端没有 `web0:window`，启动脚本只能靠 `load(url)` 决定唯一视图加载什么。要加三样：`BuiltinExport` 加一个 `platform` 位（`embed/plugin/builtin.h:67-71`，现在只有 `BuiltinModule` 有平台位，否则桌面也会看见 `load`）；`load` 以 `kCallerMain`、`BuiltinPlatform::kMobile` 进 `kAppExportLi`；宿主服务把 URL 交给唯一的 `Window` 的 `LoadUrl`。桌面构建里 `import { load } from 'web0:app'` 必须失败。
7. 唯一的窗口由客户端在 Activity 的 `WindowAndroid` 就绪后建（`Window::Create`），`load` 只导航它，不新建窗口；清单 `start` 指向的 `main.js` 由主脚本线程跑（1601、1604），它调 `allow` 声明权限、调 `load` 换网址。
8. 不引入 `android_webview` 的 glue 层：目标只依赖 `//content`，挂在 `//web0` 下；`embed/BUILD.gn` 加 `if (is_android)` 的 sources 分支（现在只有 `if (is_mac)`）与 `//ui/android`、`//components/embedder_support/android:view` 之类的依赖。

## 三、测试

- 本机（macOS，A 段）：`engine/src/third_party/ninja/ninja -C engine/out/<mac build_key> web0_plugin_host_test` 编过并跑绿，其中新增的断言是 `FindBuiltin("app", BuiltinPlatform::kMobile)` 有 `load`、`kDesktop` 没有。
- Linux 主机（B 段）：`ninja -C engine/out/<build_key> web0:libclient` 产出 `libclient.so`，随 1003 的 APK 装进 arm64 真机与 x86_64 模拟器。
- 设备（B 段）：首帧在 SurfaceControl 直连路径上屏，`adb logcat` 无 CHECK 失败、无子进程启动日志。
- 设备（B 段）：`start: "main.js"` 时脚本调 `load('app://localhost/index.html')` 后视图显示该页；`web0:window` 为 `undefined`；不调 `load` 时停在空白；`web0:app` 的 `load` 在桌面构建里不存在（macOS 上由 A 段的单测覆盖）。

## 四、相对参考路径

- `./engine/src/content/shell/android/BUILD.gn:37`
- `./engine/src/content/shell/android/BUILD.gn:218-227`
- `./engine/src/content/shell/android/BUILD.gn:225`
- `./engine/src/build/config/BUILDCONFIG.gn:263`
- `./engine/src/ui/android/java/src/org/chromium/ui/base/WindowAndroid.java:336`
- `./engine/src/ui/android/window_android.cc:99`
- `./engine/src/ui/android/window_android.h:46`
- `./engine/src/ui/android/view_android.h:141`
- `./engine/src/ui/android/view_android.h:144`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_android.h:753`
- `./engine/src/content/browser/renderer_host/compositor_impl_android.cc:287`
- `./engine/src/content/browser/renderer_host/unbounded_surface_window_android.cc:268`
- `./engine/src/content/browser/android/selection/magnifier_surface_control.cc:146`
- `./engine/src/content/public/common/content_switches.cc:649`
- `./engine/src/content/browser/renderer_host/render_process_host_impl.cc:5281`
- `./engine/src/content/browser/child_process_launcher_helper_android.cc:79-81`
- `./engine/src/content/renderer/in_process_renderer_thread.cc:30`
- `./engine/src/content/gpu/in_process_gpu_thread.h:21`
- `./embed/client/content_main_delegate.cc:74-95`
- `./embed/plugin/builtin.h:67-71`
- `./embed/plugin/builtin.cc:113-130`
- `./embed/plugin/plugin_host_test.cc:2048-2053`

## 五、验收标准与执行命令

- 本机：`bun test`（`load` 之外的表改动不影响它）与 `engine/src/third_party/ninja/ninja -C engine/out/<mac build_key> web0_plugin_host_test && engine/out/<mac build_key>/web0_plugin_host_test` 全绿，含移动端有 `load`、桌面端没有的断言。
- Linux 主机：`bun script/build.js --target aarch64-linux-android --features preset-full,jit` 后 `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:libclient` 出 `libclient.so`。
- 设备/模拟器（人工）：随 1003 的 APK 装两次，首帧、logcat、`load` 三例与空白一例全过。

### 甄别记录（2026-12-12）

- 分类 **B**（A 段：移动端 `load` 的模块表与单测）：Android 构建被上游硬限在 Linux 主机（`build/config/BUILDCONFIG.gn:263`，实测报 "Android builds are only supported on Linux"），本机一条 Android 命令都跑不了；`load` 加进 `web0:app` 的那一段是平台无关代码，`web0_plugin_host_test` 在 macOS 上能编能跑。
- 前提核对：卡面说「复用 content 的 `AndroidSurfaceControlCompositor` 并自己完成 `CompositorImpl` 的接线」，方向反了——客户端要做的是实现 `content::CompositorClient` 并 `Compositor::Create`，`CompositorImpl` 自己 `AttachCompositor`（`:287`），`AndroidSurfaceControlCompositor` 是 content 内部的实现细节，客户端不碰。已改。
- 前提核对：卡面把单进程开关当成本卡要注入的东西，实际 `embed/client/content_main_delegate.cc:74-95` 已经两半都做了；本卡只做验证，删掉「命令行注入 `kSingleProcess`」的写法。
- 前提核对：卡面写「脚本调 `load(url)`」，但 `load` 在现有 `web0:app` 里不存在（`kAppExportLi` 没有，`plugin_host_test.cc:2048-2053` 明确断言没有），移动端因此没有任何加载页面的入口。本卡补 `BuiltinExport` 的平台位、`load` 导出、宿主服务与单测；`BuiltinModule` 的平台位不够用，因为一个模块里的导出要分平台。
- 前提核对：`embed/platform/android/` 不存在，`embed/BUILD.gn` 只有 `if (is_mac)`，属本卡新建；`embed/client/window.cc` 不分平台，所以 Android 也要实现 `NativeWindow`/`PlatformWindowCapabilities`/`OpenExternal`/`HandleUnhandledKey` 四个符号，否则链接不过。
- 修订：目标文件补 `embed/BUILD.gn`、`embed/plugin/builtin.{h,cc}` 与 `plugin_host_test.cc`；合成器与挂载按源码改正；验收拆「本机单测」「Linux 主机出 `libclient.so`」「设备/模拟器人工」。
- 顺序：先做 A 段（`load` 的表与单测，本机分钟级），再在 Linux 主机上出 `libclient.so` 与 APK 骨架；真机与模拟器的首帧、logcat、`load` 三例最后。
- 落地（A 段）：`BuiltinExport` 加导出级 `platform` 位，默认 `kBuiltinPlatformAll`（桌面与移动），模块位仍决定模块本身在哪些平台可见。
- 落地（A 段）：`kAppExportLi` 新增 `load`，`cap` 为 0、`caller` 为 `kCallerMain`、`platform` 为 `BuiltinPlatform::kMobile`；同一张表服务两平台，桌面由平台位裁掉。
- 落地（A 段）：`CropBuiltin` 逐导出先过平台位（文件内 `ServesPlatform`，与 `IsBuiltinAvailable` 共用），`BuiltinSource` 经它裁剪，因此桌面构建的 `web0:app` 源码不含 `load`。
- 验证（A 段）：`bun script/build.js web0:web0_plugin_host_test` 编过，`web0_plugin_host_test` 109/109 全绿；新增 `PluginBuiltin.ALoadIsTheMobileStartupScriptsAlone` 断言移动端 `kCallerMain` 的 crop/source 含 `load`、page/worker 与桌面端都不含。
- 剩余（B 段）：`embed/client/host/runtime.cc` 的 `Runtime::MakeBuiltinExport` 尚缺 `load` 分支（移动端合成模块会向它取值，缺了会抛 no such export），需把 URL 交给唯一 `Window` 的 `LoadUrl`；之后是 Android 合成器/视图宿主与真机、模拟器验证。
