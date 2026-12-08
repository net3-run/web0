# 1101 真机探针：单进程无 JIT

目标包: patch, embed
目标文件: ./patch/iosBlink.js, ./embed/platform/ios/BUILD.gn, ./embed/platform/ios/probe/probe.mm, ./issue/ios_probe.md
前置依赖: 0202, 0403, 0502, 0503

## 一、闭环目标

在 iPhoneOS 真机上验证 `use_blink = true` 的 `//content` 能以单进程多线程、无 JIT、不链接 BrowserEngineKit 与 BrowserEngineCore、不带任何授权跑通一个页面，产出 go/no-go 结论写入 `./issue/ios_probe.md`；结论出来之前 P11 其余卡不开工。

## 二、核心设计与规范要求

1. 去 BrowserEngineKit：单进程不启动子进程，但 iphoneos 分支的构建默认把框架链进产物——content 侧 `target_platform == "iphoneos"` 分支编入 `child_process_launcher_helper_ios.mm`（`:7` 引入 BrowserEngineKit）并链 `BrowserEngineKit.framework`（`content/browser/BUILD.gn:2836` 起的 sources，`:2855` 的 frameworks），V8 侧也链（`v8/BUILD.gn:5995-5998`）。要剪的站点共八处源码四处链接：
   - 视图基类：`ui/accelerated_widget_mac/BUILD.gn:41-42` 的框架链接与 `ca_layer_frame_sink_provider.h:14` 的引入、`:22` 的基类选择（iPhone 是 `BELayerHierarchyHostingView`，tvOS 是 `UIView`，由 `BUILDFLAG(IS_IOS_TVOS)` 切换），走 tvOS 分支。
   - 按键映射：`keyboard_code_conversion_ios.mm:25`、`:216`、`:297` 的 `BEKeyEntry` 分支，走 tvOS 分支。
   - GPU 上屏：`gpu/ipc/service/image_transport_surface_overlay_mac.h:26`、`:117` 的 `BELayerHierarchy`，走 tvOS 分支。
   - kevent：`base/BUILD.gn:2401-2402`（`use_blink` 时链 `BrowserEngineCore.framework`）与 `message_pump_kqueue.cc:24-26`（`<BrowserEngineCore/BEkevent.h>`），按宏剪掉。
   - V8 写保护：`v8/src/base/build_config.h:46-50` 的 `V8_HAS_BECORE_JIT_WRITE_PROTECT` 在部署目标 ≥17.4 时自动编入（消费点 `v8/src/common/code-memory-access-inl.h:22`、`:337` 与 `v8/src/common/globals.h:367`），给该条件追加 `defined(V8_ENABLE_TURBOFAN)`（宏由 `v8_enable_turbofan` 生成，`v8/BUILD.gn:1629-1631`），无 JIT 构建落到关闭分支。
   - 文本输入见第 2 条，不换 tvOS 视图。
   部署目标保持上游的 26.0 不动（`ios_sdk_overrides.gni:12-17`），不做降版本绕行。
2. 补丁形态：`patch/iosBlink.js` 的全部规则受一个 `blink_wv_*` 构建参数控制（由 `embed/blink_wv.gni` 声明、生成器写出）；GN 站点把 iphoneos 条件改成同时判断该参数取 tvOS 分支；`//base` 与 `//v8` 不能依赖 `//blink_webview` 的 buildflag 头（依赖方向相反），由被补丁的 BUILD.gn 直接加预处理宏，C++ 站点把 `BUILDFLAG(IS_IOS_TVOS)` 条件改成同时判断该宏。`IS_IOS_TVOS` 是 `build/build_config.h` 的平台宏而非 GN 生成物，所以逐站点改。真机验证 `otool -L` 的链接表无两个框架，不带任何 `web-browser-engine` 授权也能启动（对照上游扩展授权模板 `content_process.appex.entitlements:7` 的 web-browser-engine 与 `:9` 的 cs.allow-jit）。
3. 文本输入走 iPhone 这套：`render_widget_host_view_ios_uiview.mm`（1440 行）已实现完整 `UITextInput`，对框架的依附只有几个钩子——`render_widget_host_view_ios_uiview.h:23` 的 `BETextInput` 协议、`:26` 的 `id<BETextInputDelegate>`、`:27` 的 `BETextInteraction` 成员、实现文件 `:132` 的创建与 `:735` 的 `handleKeyEntry:`（`BEKeyEntry`）。文件里的 `BETextPosition`、`BETextRange`、`BETextSelectionHandles`、`BETextSelectionRect` 是本地类（`:27`、`:45`、`:80`、`:107` 的 `@interface`），不是框架类型，原样保留。补丁摘掉钩子协议与成员，让它成为普通 `UIView<UITextInput>`，按键改走 UIKit 入口；`ios_extended_text_input_traits.*`（`BEExtendedTextInputTraits`）随协议一起去掉，不采用 tvOS 的 `UITextField` 取巧路径。摘钩子后软键盘、中文输入法候选上屏与选区手柄的逐项真机验证是探针风险一。
4. 单进程：默认只有 tvOS 追加 `--single-process`（`content_main.cc:284-291`），探针自行注入 `switches::kSingleProcess` 并显式调 `RenderProcessHost::SetRunRendererInProcess(true)`；渲染线程是 `Chrome_InProcRendererThread`（`in_process_renderer_thread.cc:30`）。`//content` 依赖只在 `use_blink = true` 下合法（`build/config/features.gni:41`、`content/BUILD.gn:13`；`use_blink` 关闭时被 `ios_assert_no_deps` 拦截，`ios/build/config.gni:11`、`:30-31`）。
5. 无 JIT：`args.gn` 显式写 `v8_enable_lite_mode = true`（iphoneos 上游默认 `!use_blink`，`v8/gni/v8.gni:177-193`；全局默认 `v8.gni:116`）；`jit` 特性由生成器按 `is_ios_ban` 拒绝并报数值错误码（`./script/lib/featureTable.js:66`）。Wasm 关闭；或开 `v8_enable_drumbrake` 加 `v8_enable_webassembly` 并运行期传 `--wasm-jitless`（0502 的闭环；反向蕴含只在 tvOS 编译，`flag-definitions.h:2350-2355`）。真机用 `vmmap` 断言进程无可写可执行的匿名映射。
6. 进程内 GPU 线程在 iOS 上走 Metal（0503 的 Graphite + Dawn）能否正常出图，是探针要回答的独立一项；tvOS 分支的上屏与按键代码上游只给 tvOS 编过，在 iPhoneOS SDK 上能否编过、跑通是探针风险二。
7. 插件：一个 Rust cdylib（`aarch64-apple-ios`）包成 framework 放进探针 App，`base::LoadNativeLibrary`（`native_library.h:73`，apple 实现走 dlopen，`native_library_apple.mm:33`）加载并按名调到 `blink_plugin_main`。快速调用在无 JIT 下永远走慢路径（只有 TurboFan 优化过的调用点才走，0307 第 1 条），iOS 只验慢路径。

## 三、测试

- `bun patch.js --check` 对 `iosBlink` 规则集全绿；`gn gen` 加 `ninja` 编 iPhoneOS 目标无链接与宏冲突错误。
- 真机启动：无授权启动成功，`otool -L` 无 BrowserEngineKit 与 BrowserEngineCore，页面渲染出首帧，`vmmap` 无 RWX 匿名映射。
- 输入法逐项：软键盘弹出、拼音候选上屏、选区手柄拖动。
- 插件 framework 加载与 `blink_plugin_main` 调用成功。
- 失败时把失败点（链接错误、启动 CHECK、渲染断言、输入缺陷）记入 `./issue/ios_probe.md` 作为 no-go 证据。

## 四、相对参考路径

- `./engine/src/content/browser/child_process_launcher_helper_ios.mm:7`
- `./engine/src/content/browser/BUILD.gn:2836`
- `./engine/src/content/browser/BUILD.gn:2855`
- `./engine/src/v8/BUILD.gn:5995-5998`
- `./engine/src/ui/accelerated_widget_mac/BUILD.gn:41-42`
- `./engine/src/ui/accelerated_widget_mac/ca_layer_frame_sink_provider.h:14`
- `./engine/src/ui/accelerated_widget_mac/ca_layer_frame_sink_provider.h:22`
- `./engine/src/ui/events/keycodes/keyboard_code_conversion_ios.mm:25`
- `./engine/src/ui/events/keycodes/keyboard_code_conversion_ios.mm:216`
- `./engine/src/ui/events/keycodes/keyboard_code_conversion_ios.mm:297`
- `./engine/src/gpu/ipc/service/image_transport_surface_overlay_mac.h:26`
- `./engine/src/gpu/ipc/service/image_transport_surface_overlay_mac.h:117`
- `./engine/src/base/BUILD.gn:2401-2402`
- `./engine/src/base/message_loop/message_pump_kqueue.cc:24-26`
- `./engine/src/v8/src/base/build_config.h:46-50`
- `./engine/src/v8/src/common/code-memory-access-inl.h:22`
- `./engine/src/v8/src/common/code-memory-access-inl.h:337`
- `./engine/src/v8/src/common/globals.h:367`
- `./engine/src/v8/BUILD.gn:1629-1631`
- `./engine/src/build/config/ios/ios_sdk_overrides.gni:12-17`
- `./engine/src/content/app/ios/appex/content_process.appex.entitlements:7`
- `./engine/src/content/app/ios/appex/content_process.appex.entitlements:9`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_ios_uiview.h:23`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_ios_uiview.h:26`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_ios_uiview.h:27`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_ios_uiview.mm:27`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_ios_uiview.mm:45`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_ios_uiview.mm:80`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_ios_uiview.mm:107`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_ios_uiview.mm:132`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_ios_uiview.mm:735`
- `./engine/src/content/app/content_main.cc:284-291`
- `./engine/src/content/renderer/in_process_renderer_thread.cc:30`
- `./engine/src/build/config/features.gni:41`
- `./engine/src/content/BUILD.gn:13`
- `./engine/src/ios/build/config.gni:11`
- `./engine/src/ios/build/config.gni:30-31`
- `./engine/src/v8/gni/v8.gni:116`
- `./engine/src/v8/gni/v8.gni:177-193`
- `./engine/src/v8/src/flags/flag-definitions.h:2350-2355`
- `./engine/src/base/native_library.h:73`
- `./engine/src/base/native_library_apple.mm:33`
- `./script/lib/featureTable.js:66`

## 五、验收标准与执行命令

- go/no-go 结论与依据写入 `./issue/ios_probe.md`：go 则 1102 至 1104 解锁；no-go 则 P11 搁置并在本目录 README 标注依据。执行链为 `bun script/chromiumSync.js --init --sync`、`bun patch.js --apply`、`bun script/build.js --features <列表>`，产物在 `engine/out/<build_key>`。
