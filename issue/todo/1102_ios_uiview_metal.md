# 1102 iOS UIView 与 Metal 宿主

目标包: embed
目标文件: ./embed/platform/ios/client_shell.h, ./embed/platform/ios/client_shell.mm
前置依赖: 1101

## 一、闭环目标

客户端自己的 `UIViewController` 与窗口承载 `//content` 的 iOS 视图，Metal 上屏，触控、软键盘与前后台生命周期跑通；事件循环就是 UIKit 主循环，不换泵。

## 二、核心设计与规范要求

1. 范围与挂载：仅 `use_blink = true` 构建可用（`use_blink` 关闭时被 `ios_assert_no_deps` 拦截，`ios/build/config.gni:11`、`:30-31`）。content 的 iOS 视图源文件在 `content/browser/BUILD.gn:2815` 的 `is_ios` 分支编入，iphoneos 部分的取舍按 1101 的补丁结论（`:2837`、`:2856`）。客户端自建 `UIWindow` 与 `UIViewController`：`WebContentsViewIOS::GetNativeView()` 给的是一棵 `UIScrollView`（`content/browser/web_contents/web_contents_view_ios.mm:72-77`，滚动关掉、`autoresizingMask` 宽高自适应），`RenderWidgetHostViewIOS` 的 `RenderWidgetUIView` 是它的子视图（`content/browser/renderer_host/render_widget_host_view_ios.mm:107`，`autoresizingMask` 在 `render_widget_host_view_ios_uiview.mm:135`）。平台层把它加进自己的根视图即可，宽高由 autoresizingMask 跟随；不设 `contentScaleFactor`（上游 iOS 视图没有这一项）。
2. 平台接口：`embed/client/window.cc` 不分平台，iOS 同样要提供 `embed/platform/native_window.h` 的 `web0::NativeWindow`、`PlatformWindowCapabilities()`、`OpenExternal()` 与 `HandleUnhandledKey()`（调用点 `window.cc:207`、`window_mgr.cc:116`、`security.cc:154`、`window.cc:559`）。唯一视图的 `NativeWindow` 里只有 `Show`/`Hide`/`SetTitle` 有实际动作（标题只记不改），其余为空实现；能力表全为假（`multi_window`、`frameless`、`transparent`、`on_top`、`skip_taskbar`、`ignore_mouse`、`forward_mouse`、`move`、`drag`、`tray`、`show_hide`、`live_shape`）；`OpenExternal` 用 `UIApplication openURL:`，`HandleUnhandledKey` 返回 false。实现与 `client_shell` 放在同一对文件里，移动端只有一个视图，不拆第二个平台文件。
3. 事件循环：iOS 的 UI 泵是 `MessagePumpCFRunLoop`（`base/message_loop/message_pump.cc:205-210`，注释原话是 native runloop 必需），跑在调用 `ContentMain` 的线程，即 UIKit 主线程；0202 已定客户端拥有消息循环、不换泵。startup tasks 在 iOS 上**同步**跑完：`content/browser/browser_main_loop.cc:1008` 只把 `InterceptMainMessageLoopRun` 塞进 startup tasks，`:1023` 走 `RunAllTasksNow(false)`，与桌面同一条路；`SynchronouslyFlushStartupTasks`（`:1055`）只在 Android 编入，iOS 用不到。引擎 ready 语义因此与桌面一致（1002 第 2 条把 Android 的异步路径单独处理）。
4. 输入：文本输入走 1101 摘钩子后的 `UIView<UITextInput>` 路径，软键盘、中文输入法与选区手柄沿用 1101 的真机结论；多点触控经 RWHV 的手势链。前后台：`UIApplicationDidEnterBackgroundNotification` 时压内存并停合成，回前台恢复；实现照 `RenderWidgetHostViewIOS` 的可见性接口，不自己维护一套。
5. 上屏：Graphite + Dawn Metal（0503），CAMetalLayer 承载；外接屏幕与缩放变化只验证不清退。0503 未落地时按上游默认（Ganesh）出图，不把强制 Graphite 写进验收。
6. 入口是启动脚本（1601、1604）：清单 `start` 指向 `.js`，主脚本线程跑它，脚本调 `allow` 声明权限、调 `load(url)` 决定唯一的视图加载什么。`load` 由 1001 加进 `web0:app`（移动端专用导出），本卡直接用；`web0:window` 不可导入，能力表里 `win:*` 一项都不授予。
7. 资源：pak、V8 快照与 ICU 放在 App 包根目录；`PakPath()` 的 Apple 分支用 `base::apple::PathForFrameworkBundleResource`（`embed/client/content_main_delegate.cc:41-51`），它落到 `FrameworkBundle()`，没有 framework 时就是 `NSBundle.mainBundle`（`base/apple/bundle_locations.mm:55-60`），所以 iOS 的 App 包直接可用，不改代码。

## 三、测试

- 本机（A 段）：`engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0`（iOS 模拟器目标）编过；`web0_plugin_host_test` 里移动端 `load` 的断言仍绿（1001 的 A 段）。
- 模拟器（A/B 段）：网页加载、惯性滚动、软键盘中文输入、前后台切换不崩溃。
- 真机（B 段）：同上一遍，另加安全区与横竖屏。
- 设备（B 段）：`start: "main.js"` 时脚本调 `load('app://localhost/index.html')` 后视图显示该页；`web0:window` 为 `undefined`。

## 四、相对参考路径

- `./engine/src/content/browser/BUILD.gn:2815`
- `./engine/src/content/browser/BUILD.gn:2837`
- `./engine/src/content/browser/BUILD.gn:2856`
- `./engine/src/content/browser/web_contents/web_contents_view_ios.mm:72-77`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_ios.mm:107`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_ios_uiview.mm:135`
- `./engine/src/base/message_loop/message_pump.cc:205-210`
- `./engine/src/content/browser/browser_main_loop.cc:1008`
- `./engine/src/content/browser/browser_main_loop.cc:1023`
- `./engine/src/content/browser/browser_main_loop.cc:1055`
- `./engine/src/ios/build/config.gni:11`
- `./engine/src/ios/build/config.gni:30-31`
- `./engine/src/base/apple/bundle_locations.mm:55-60`
- `./embed/platform/native_window.h`
- `./embed/client/window.cc:207`
- `./embed/client/window_mgr.cc:116`
- `./embed/client/security.cc:154`
- `./embed/client/content_main_delegate.cc:41-51`

## 五、验收标准与执行命令

- 本机：iOS 模拟器目标 `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 编过（需要 1101 的 `gn gen` 修复与 `use_blink`），产物在 `engine/out/<build_key>`。
- 模拟器（人工）：渲染、输入、前后台与 `load` 三例通过。
- 真机（人工）：同上加安全区与横竖屏；`web0:window` 为 `undefined`。

### 甄别记录（2026-12-12）

- 分类 **B**（A 段：模拟器目标能在本机 Xcode 27.2 上编，设备与真机是 B）：本卡自己的活是 ObjC 视图与平台接口，引擎由 1101 的 C 段提供；模拟器运行在本机可做，真机要设备与签名。
- 前提核对：卡面把 startup tasks 写成「iOS 与 Android 一样异步推进」，与本版源码不符：`:1021` 的 `StartRunningTasksAsync()` 只在 `IS_ANDROID` 里，iOS 走 `:1023` 的 `RunAllTasksNow(false)`，与桌面同一条同步路径；`SynchronouslyFlushStartupTasks`（`:1055`）只在 Android 编入。已改。
- 前提核对：卡面说「把 `RenderWidgetHostViewIOS` 的 `RenderWidgetUIView` 加进自己的视图层级」，中间还有一层：`GetNativeView()` 给的是 `WebContentsViewIOS` 自建的 `UIScrollView`（`web_contents_view_ios.mm:72-77`），`RenderWidgetUIView` 是它的子视图（`render_widget_host_view_ios.mm:107`）；平台层接那棵 scroll view，`autoresizingMask` 让宽高跟随。已改。
- 前提核对：卡面要求「再设 `contentScaleFactor`」，上游 iOS 视图没有这一项（`content/browser/renderer_host/` 下无 `contentScaleFactor`），已删。
- 前提核对：行号错位已修：`content/browser/BUILD.gn` 的 `is_ios` 分支在 `:2815`、iphoneos 在 `:2837`、`BrowserEngineKit.framework` 在 `:2856`。
- 前提核对：`web0:window` 与 `load` 的关系按 1001 的结论：`load` 是 `web0:app` 的移动端导出，本卡不重复实现；`web0:window` 不存在。
- 修订：目标文件维持两个（移动端不拆第二个窗口文件）；补 `NativeWindow` 四个符号与能力表全假；补资源路径的 Apple 分支结论（不改代码）；验收拆本机模拟器编、模拟器跑、真机人工。
- 顺序：等 1101 的 `gn gen` 与引擎就绪，先出模拟器包跑通渲染与 `load`，再上真机验输入与安全区。
