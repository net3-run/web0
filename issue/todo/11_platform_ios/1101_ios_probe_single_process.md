# 1101 真机探针：单进程无 JIT

目标包: patch, embed, script
目标文件: ./patch/rule/iosBlink.js, ./patch/lib/ruleRegistry.js, ./script/lib/baseGn.js, ./script/lib/gnArg.js, ./script/lib/gnRun.js, ./script/gnGen.test.js, ./embed/platform/ios/BUILD.gn, ./embed/platform/ios/probe/probe.mm, ./issue/ios_probe.md
前置依赖: 0202, 0403, 0502, 0503

## 一、闭环目标

在 iPhoneOS 真机上验证 `use_blink = true` 的 `//content` 能以单进程多线程、无 JIT、不链接 BrowserEngineKit 与 BrowserEngineCore、不带任何授权跑通一个页面，产出 go/no-go 结论写入 `./issue/ios_probe.md`；结论出来之前 P11 其余卡不开工。

## 二、核心设计与规范要求

1. 先让 iOS 的 `gn gen` 能过，这是本卡的第一步（2026-12-12 实测）：`//web0:web0` 依赖 `//content`，而 iOS 上 `use_blink` 默认关（`build/config/features.gni:41`），`gn gen` 直接停在 `content/BUILD.gn:13` 的 `assert(use_blink)`。生成器现在只写 `target_os`/`target_cpu` 与特性参数，所以要加两条平台行：`use_blink = true`（`target_os == "ios"`）与 `target_environment`（`build/config/apple/mobile_config.gni:9` 的默认是空串且注明 Must be specified，device 与 simulator 两个值都要能选）。做法是 `script/lib/baseGn.js` 加一个按 `target_os` 过滤的常量、`script/lib/gnArg.js` 在 Target 段后写出，`script/lib/gnRun.js` 加 `--target-env`（默认 `device`）只对 iOS 生效；`script/gnGen.test.js` 用 `--dry-run` 的文本断言。
2. 第二条是上游在 iOS 上的构建错误，实测挡住一切 iOS 目标：`gn gen` 报 `Duplicate output file`，`//components:components_unittests` 的 `components_unittests.app` 里同一份 `bert_page_topics_model.tflite` 出现两次——`components/optimization_guide/core/BUILD.gn:958` 的 `bundle_data("unit_tests_bundle_data")` 直接列了它，`components/test/BUILD.gn:100-103` 的 `bundle_data_from_filelist("optimization_guide_test_bundle_data")` 又经 `components/test/data/optimization_guide/unit_tests_bundle_data.filelist`（第 12 行）列了一次。用 `patch/rule/iosBlink.js` 的一条 `OP_REPLACE` 规则把 filelist 里那一行去掉（或让 `bundle_data` 只在非 iOS 上存在），`--root-target=//web0:web0` 不解决这个错误（实测）。
3. 去 BrowserEngineKit：单进程不启动子进程，但 iphoneos 分支的构建默认把框架链进产物——content 侧 `target_platform == "iphoneos"` 分支编入 `child_process_launcher_helper_ios.mm`（`:7` 引入 BrowserEngineKit）并链 `BrowserEngineKit.framework`（`content/browser/BUILD.gn:2837` 起的 sources，`:2856` 的 frameworks），V8 侧也链（`v8/BUILD.gn:5995-5998`）。要剪的站点是五处源码加文本输入一处、四处链接：
   - 视图基类：`ui/accelerated_widget_mac/BUILD.gn:41-42` 的框架链接与 `ca_layer_frame_sink_provider.h:14` 的引入、`:22` 的基类选择（iPhone 是 `BELayerHierarchyHostingView`，tvOS 是 `UIView`，由 `BUILDFLAG(IS_IOS_TVOS)` 切换），走 tvOS 分支。
   - 按键映射：`ui/events/keycodes/keyboard_code_conversion_ios.mm:25`、`:216`、`:297` 的 `BEKeyEntry` 分支，走 tvOS 分支。
   - GPU 上屏：`gpu/ipc/service/image_transport_surface_overlay_mac.h:26`、`:117` 的 `BELayerHierarchy`，走 tvOS 分支。
   - kevent：`base/BUILD.gn:2401-2402`（`use_blink` 时链 `BrowserEngineCore.framework`）与 `base/message_loop/message_pump_kqueue.cc:24-26`（`<BrowserEngineCore/BEkevent.h>`），按宏剪掉。
   - V8 写保护：`v8/src/base/build_config.h:46-50` 的 `V8_HAS_BECORE_JIT_WRITE_PROTECT` 在部署目标 ≥17.4 时自动编入（消费点 `v8/src/common/code-memory-access-inl.h:22`、`:337` 与 `v8/src/common/globals.h:367`），给该条件追加 `defined(V8_ENABLE_TURBOFAN)`（宏由 `v8_enable_turbofan` 生成，`v8/BUILD.gn:1629-1631`），无 JIT 构建落到关闭分支。
   - 文本输入见第 5 条，不换 tvOS 视图。
4. 补丁形态：`patch/rule/iosBlink.js` 的全部规则受一个 `web0_*` 构建参数控制（由 `embed/web0.gni` 声明、生成器写出）；GN 站点把 iphoneos 条件改成同时判断该参数取 tvOS 分支；`//base` 与 `//v8` 不能依赖 `//web0` 的 buildflag 头（依赖方向相反），由被补丁的 BUILD.gn 直接加预处理宏，C++ 站点把 `BUILDFLAG(IS_IOS_TVOS)` 条件改成同时判断该宏。`IS_IOS_TVOS` 是 `build/build_config.h` 的平台宏而非 GN 生成物，所以逐站点改。模块登记在 `patch/lib/ruleRegistry.js` 的 `MODULE_LI`，规则遵守三态与漂移语义。
5. 文本输入走 iPhone 这套：`render_widget_host_view_ios_uiview.mm` 已实现完整 `UITextInput`，对框架的依附只有几个钩子——`render_widget_host_view_ios_uiview.h:23` 的 `BETextInput` 协议、`:26` 的 `id<BETextInputDelegate>`、`:27` 的 `BETextInteraction` 成员、实现文件 `:132` 的创建与 `:735` 的 `handleKeyEntry:`（`BEKeyEntry`）。文件里的 `BETextPosition`、`BETextRange`、`BETextSelectionHandles`、`BETextSelectionRect` 是本地类（`:27`、`:45`、`:80`、`:107` 的 `@interface`），不是框架类型，原样保留。补丁摘掉钩子协议与成员，让它成为普通 `UIView<UITextInput>`，按键改走 UIKit 入口；`ios_extended_text_input_traits.*`（`BEExtendedTextInputTraits`）随协议一起去掉，不采用 tvOS 的 `UITextField` 取巧路径。摘钩子后软键盘、中文输入法候选上屏与选区手柄的逐项真机验证是探针风险一。
6. 部署目标保持上游的 26.0 不动（`build/config/ios/ios_sdk_overrides.gni:12-17`，`use_blink` 为真时即是 26.0），本机 Xcode 27.2 带 iOS 27.2 SDK，能编。
7. 单进程不用探针自己注入：客户端已经在 `embed/client/content_main_delegate.cc:74-95` 追加 `switches::kSingleProcess` 并调 `RenderProcessHost::SetRunRendererInProcess(true)`；探针验的是「真机上没有子进程起来」与渲染器在 `Chrome_InProcRendererThread`（`content/renderer/in_process_renderer_thread.cc:30`）上。上游只对 tvOS 默认追加 `--single-process`（`content/app/content_main.cc:284-291`），客户端不依赖它。`//content` 只在 `use_blink = true` 下可依赖（`content/BUILD.gn:13`；`use_blink` 关闭时被 `ios_assert_no_deps` 拦截，`ios/build/config.gni:11`、`:30-31`）。
8. 无 JIT：`args.gn` 显式写 `v8_enable_lite_mode = true`（iphoneos 上游默认 `!use_blink`，`v8/gni/v8.gni:177-193`；全局默认 `v8.gni:116`）；`jit` 特性由生成器按 `is_ios_ban` 拒绝并报数值错误码（`./script/lib/featureTable.js:69`）。Wasm 关闭；或开 `v8_enable_drumbrake` 加 `v8_enable_webassembly` 并运行期传 `--wasm-jitless`（0502 的闭环；反向蕴含只在 tvOS 编译，`flag-definitions.h:2350-2355`）。真机用 `vmmap` 断言进程无可写可执行的匿名映射。
9. 进程内 GPU 线程在 iOS 上走 Metal（0503 的 Graphite + Dawn）能否正常出图，是探针要回答的独立一项；tvOS 分支的上屏与按键代码上游只给 tvOS 编过，在 iPhoneOS SDK 上能否编过、跑通是探针风险二。
10. 插件：一个 Rust cdylib（`aarch64-apple-ios`）包成 framework 放进探针 App，`base::LoadNativeLibrary`（`native_library.h:73`，apple 实现走 dlopen，`native_library_apple.mm:33`）加载并按名调到 `web0_plugin_main`。快速调用在无 JIT 下永远走慢路径（只有 TurboFan 优化过的调用点才走，0307 第 1 条），iOS 只验慢路径。
11. 本卡不写 `patch/rule/iosBlink.js` 之外的规则模块：iOS 的 `use_blink`/`target_environment` 走生成器，不靠补丁；`--check` 必须零漂移。

## 三、测试

- 本机（macOS，A 段）：`bun patch.js --apply` 后 `bun patch.js --check` 全绿；`bun test script/gnGen.test.js`；`engine/src/third_party/depot_tools/gn gen` 到 iOS 目标能过（`use_blink = true`、`target_environment` 指定后，`Duplicate output file` 已被规则摘掉），这一步在 Xcode 27.2 的本机可做。
- 本机（A 段）：`bun script/gnGen.js --target aarch64-apple-ios --target-env simulator --features preset-full --dry-run --no-cc-wrapper | grep -E '^(use_blink|target_environment|v8_enable_lite_mode) = '` 三行齐。
- 本机（C 段，需全量重编）：`bun script/build.js --target aarch64-apple-ios --features preset-full` 编 iPhoneOS 目标无链接与宏冲突错误。
- 真机（B 段）：无授权启动成功，`otool -L` 无 BrowserEngineKit 与 BrowserEngineCore，页面渲染出首帧，`vmmap` 无 RWX 匿名映射。
- 真机（B 段）：输入法逐项（软键盘弹出、拼音候选上屏、选区手柄拖动）；插件 framework 加载与 `web0_plugin_main` 调用成功。
- 失败时把失败点（链接错误、启动 CHECK、渲染断言、输入缺陷）记入 `./issue/ios_probe.md` 作为 no-go 证据。

## 四、相对参考路径

- `./engine/src/build/config/features.gni:41`
- `./engine/src/content/BUILD.gn:13`
- `./engine/src/build/config/apple/mobile_config.gni:9`
- `./engine/src/build/config/apple/mobile_config.gni:103`
- `./engine/src/components/optimization_guide/core/BUILD.gn:958`
- `./engine/src/components/test/BUILD.gn:100-103`
- `./engine/src/content/browser/child_process_launcher_helper_ios.mm:7`
- `./engine/src/content/browser/BUILD.gn:2837`
- `./engine/src/content/browser/BUILD.gn:2856`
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
- `./engine/src/ios/build/config.gni:11`
- `./engine/src/ios/build/config.gni:30-31`
- `./engine/src/v8/gni/v8.gni:116`
- `./engine/src/v8/gni/v8.gni:177-193`
- `./engine/src/v8/src/flags/flag-definitions.h:2350-2355`
- `./engine/src/base/native_library.h:73`
- `./engine/src/base/native_library_apple.mm:33`
- `./embed/client/content_main_delegate.cc:74-95`
- `./script/lib/featureTable.js:69`
- `./patch/lib/ruleRegistry.js`

## 五、验收标准与执行命令

- 本机：`bun patch.js --check` 全绿；`bun test script/gnGen.test.js` 全绿；`bun script/gnGen.js --target aarch64-apple-ios --target-env simulator --features preset-full --dry-run --no-cc-wrapper` 的输出里有 `use_blink = true`、`target_environment = "simulator"`、`v8_enable_lite_mode = true` 三行。
- 本机：`engine/src/third_party/depot_tools/gn gen /tmp/web0-ios --args='target_os="ios" target_cpu="arm64" target_environment="simulator" use_blink=true is_official_build=true is_component_build=false symbol_level=0 root_extra_deps=["//web0:web0"]'` 退出码 0（现在停在 `Duplicate output file`，本卡的规则摘掉它之后才成立）。
- C 段（全量重编）：iPhoneOS 的 `ninja` 编过，产物在 `engine/out/<build_key>`。
- 真机（人工）：go/no-go 结论与依据写入 `./issue/ios_probe.md`：go 则 1102 至 1104 解锁；no-go 则 P11 搁置并在本目录 README 标注依据。

### 甄别记录（2026-12-12）

- 分类 **C**：本卡的核心是给上游打补丁再全量重编 iPhoneOS 引擎；A 段是补丁规则与 `gn gen`（本机 Xcode 27.2 可验，`gn gen` 不需要编译），真机启动、`otool -L`、`vmmap`、输入法与 framework 加载是 B 段。
- 前提核对：卡面的执行链缺两步，实测都挡住 iOS：其一，生成器不写 `use_blink`，iOS 的 `gn gen` 停在 `content/BUILD.gn:13` 的断言；其二，`target_environment` 的默认是空串（`build/config/apple/mobile_config.gni:9`），不指定就撞 `:103` 的断言。两条都已写成第 1 条的生成器改动（A 段）。
- 前提核对：`gn gen` 指定 `use_blink = true` 之后仍失败——`//components:components_unittests` 在 iOS 上 `Duplicate output file`（`bert_page_topics_model.tflite` 被 `components/optimization_guide/core/BUILD.gn:958` 的 `bundle_data` 与 `components/test/BUILD.gn:100-103` 的 filelist 各列一次），`--root-target=//web0:web0` 也不绕过（2026-12-12 实测三组参数）。这是卡面没有的上游障碍，写成第 2 条，由 `iosBlink.js` 的一条规则去掉 filelist 里那一行。
- 前提核对：`patch/iosBlink.js` 的位置不对，规则模块在 `patch/rule/` 并在 `patch/lib/ruleRegistry.js` 的 `MODULE_LI` 里登记；目标文件已改。
- 前提核对：行号错位已修：`content/browser/BUILD.gn` 的 iphoneos 分支在 `:2837`、`BrowserEngineKit.framework` 在 `:2856`（原写 2836/2855）；`script/lib/featureTable.js` 的 `is_ios_ban` 在 `:69`（原写 66）。
- 前提核对：单进程不再「探针自行注入」——客户端 `content_main_delegate.cc:74-95` 已经两半都做了；第 7 条改成验证真机没有子进程。
- 修订：目标文件补生成器三件与规则登记；补 `gn gen` 的两个阻断项与一条 `Duplicate output file`；验收拆「本机补丁与 `gn gen`」「全量重编」「真机人工」。
- 顺序：先做 A 段（生成器两条平台参数、`iosBlink.js` 的规则、`gn gen` 过），再全量重编 iPhoneOS；真机探针最后，go/no-go 写 `issue/ios_probe.md`。
- 落地（A 段）：iOS 的 `use_blink` 与 `target_environment` 进生成器——`script/lib/baseGn.js` 的 `PLATFORM_LI` 按 `target_os` 过滤，`script/lib/gnArg.js` 在 Target 段后写出，`script/lib/gnRun.js` 的 `--target-env`（`device`/`simulator`）只对 iOS 生效；`script/gnGen.test.js` 已覆盖三条文本断言。
- 落地（A 段）：`patch/rule/iosBlink.js` 用一条 `OP_REPLACE` 把 `components/optimization_guide/core/BUILD.gn:958` 的 `bundle_data("unit_tests_bundle_data")` 换成 `if (is_ios) { group(...) } else { bundle_data(...) }`，iOS 上保留 filelist 作为三个文件的唯一提供者；`components_unittests` 与 `components_browsertests` 的包都不缺文件，`patch/lib/ruleRegistry.js` 已登记。
- 落地（A 段）：本机 iOS 模拟器 `gn gen` 通过（`target_os="ios" target_cpu="arm64" target_environment="simulator" use_blink=true ...`，27956 个目标，退出 0）；`bun patch.js --check` 20 条全 applied，`bun test script/gnGen.test.js` 23 通过。
- 注意：`--target-env` 默认 `device`（卡面口径）；用 `aarch64-apple-ios-sim` 而不传 `--target-env simulator` 会写成 device，1104 走模拟器时需显式传。设备 `gn gen` 另需代码签名身份，本机 0 个可用身份，停在 `find_signing_identity.py`，与构建图无关。
- 剩余：C 段 iPhoneOS 全量 `ninja` 与 B 段真机探针（无授权启动、`otool -L` 无 BrowserEngineKit/BrowserEngineCore、首帧、`vmmap` 无 RWX、输入法与插件 framework）仍待执行；本次未跑全量 `./test.sh`，未提交、未推送。
