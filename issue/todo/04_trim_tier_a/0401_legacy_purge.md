# 0401 永久剔除与构建基线

目标包: script, embed
目标文件: ./script/lib/baseGn.js, ./script/gnGen.test.js, ./embed/BUILD.gn
前置依赖: 0105, 0201

## 一、闭环目标

固化全构建共享的 `args.gn` 基线与永久剔除清单：161 已删除的模块（NaCl、WebSQL、AppCache、FTP、PPAPI）不再出现在任何参数里，客户端用不上的组件与调试设施在所有特性组合下关闭，基线参数（official/debug/dcheck/PGO/ThinLTO）的推导关系显式成文。原卡要把 extensions、supervised_users 与 Safe Browsing 也关掉，实测它们与 PDF、打印、SwiftShader 一起被根构建图锁在上游默认值上，改由 0201 的根构建图补丁解锁。`gnGen.js` 的固定基线改由本卡模块提供，另交付体积优先的代码生成特性 `opt-size`。

## 二、核心设计与规范要求

1. `script/lib/baseGn.js` 导出两组常量供 `gnGen.js`（0105）拼装 `args.gn`：
   - 构建基线 `BASE_LI`：`is_official_build = true`、`is_component_build = false`、`symbol_level = 0`、`blink_symbol_level = 0`、`v8_symbol_level = 0`、`chrome_pgo_phase = 0`、`dcheck_always_on = false`、`treat_warnings_as_errors = false`。
   - 永久剔除清单 `PURGE_LI`：media remoting、校验型命令解码器、GWP-ASan、cppgc 对象名、内存协调调试页、paint preview、harfrust 的 gfx 接入、IAMF；macOS 专用一组：ANGLE 的 GL 与 Vulkan 后端及其 Vulkan 信息工具、Dawn 的 SwiftShader、Tint 的 GLSL 与 HLSL 写出端。
   - 清单逐项量过（2026-12-08，把一项打开后数 `//blink_webview:blink_webview_core` 闭包多出的目标文件）：Dawn 的 SwiftShader 514 个、ANGLE 的 Vulkan 161 个、media remoting 104 个、IAMF 84 个、ANGLE 的 GL 44 个、Tint 的 HLSL 与 GLSL 写出端 32 与 20 个。`enable_remoting`、`angle_enable_cgl` 与 `angle_enable_swiftshader` 在这个构建里毫无变化，不进清单：第一个只属于 Chrome 层，后两个在 GL 与 Vulkan 关掉之后没有读者。
   - `use_thin_lto` 不在基线里：客户端由 GN 做最终链接，取上游 official 构建的默认值（0105）。
   - 一项是 `[name, value]`，第三个位置可带生效的 `target_os` 列表。macOS 走 Metal，其余后端在那里是死代码；其他平台的后端由各自的平台卡登记。
2. 基线推导关系写成注释，防止后来者把显式项"简化"掉：
   - `is_debug = !is_official_build`，official 构建自动得到 release，二者互斥有断言。
   - `dcheck_always_on` 默认为 `(build_with_chromium && !is_official_build) || dcheck_is_configurable`：非 official 的 Chromium 构建默认 true，必须显式写 false。
   - `chrome_pgo_phase` 默认 0，但 official 且 `!dcheck_always_on` 时被自动改写为 2；没有 PGO profile 的嵌入构建必须显式写 0。
   - `use_thin_lto` 推导含 `is_official_build` 与 `chrome_pgo_phase != 1`，三项互相耦合，一起显式写。
3. 清单里禁止出现的参数名：`enable_nacl` 与 `use_crashpad`（161 全仓零命中，不存在）；`enable_safe_browsing`（已改名 `safe_browsing_mode`）；`enable_service_discovery`（chrome/ 层变量，content 嵌入不入图）。WebSQL、AppCache、FTP、PPAPI 已在上游删除，无需处理，基线注释只记一句。
4. 根构建图的锁（2026-12-08 逐个用真实 `gn gen` 试过）：桌面上 `gn gen` 求值根 `BUILD.gn` 的全部目标，其中有无条件依赖的 Chrome 目标。它们文件开头的 `assert()` 与"只有开关开着才存在"的依赖，让下面这些 `declare_args` 参数不能从 `args.gn` 关掉：
   - `enable_extensions = false`、`enable_supervised_users = false`：`chrome/common/BUILD.gn:327` 与 `chrome/test/BUILD.gn:71` 断言。
   - `enable_pdf = false`：`chrome/browser/pdf/BUILD.gn:9` 断言。
   - `enable_printing = false`：打印预览断言 `enable_print_preview`，而它要求 PDF。
   - `enable_swiftshader = false`：`chrome:swiftshader_binaries` 与 `content_shell_swiftshader_binaries` 依赖只在开着时存在的 `//ui/gl:swiftshader_vk_library_copy`。
   - `safe_browsing_mode = 0`：下载与反馈目标依赖只在 1、2 档存在的 Safe Browsing 目标。
   - 另有 `enable_screen_ai_service`、`enable_on_device_translation`、`enable_captive_portal_detection`、`enable_plugins`、`enable_compose`、`enable_library_cdms`、`enable_speech_service`、`enable_guest_view`、`enable_guest_contents`，各有断言或缺失的依赖，它们本来就不在规划里。
   - 要关这些开关，得先让 `gn gen` 不再求值那些 Chrome 目标，归 0201 的 `patch/buildMount.js`。
5. 编不过的参数：有的开关通过 `gn gen`，到编译才失败，闭包扫描也拦不住，只能真编一次。`chrome_wide_echo_cancellation_supported = false` 连带关掉 `SYSTEM_LOOPBACK_AS_AEC_REFERENCE`，而 `media/audio/mac/audio_manager_mac.cc:62` 在没有这个 buildflag 保护的地方用了 `kSystemLoopbackAsAecReference`，不进清单，原因记在 `baseGn.js` 的注释里。`is_p2p_enabled = false` 同理，归 0604 的 `webrtc` 补丁一起处理。
6. `gn gen` 通过不等于参数有效。核对一个开关，把它单独叠在最小参数上，`gn gen` 之后用 `ninja -t commands` 数 `content/shell:content_shell` 与 `//blink_webview:blink_webview_core` 两个目标的构建闭包：目标文件数与变化的命令行都是 0，这个参数就动不了产物。按这个办法筛掉的有 `enable_trace_logging`（全仓无人读取）、`enable_harfrust`、`skia_enable_skshaper`、`libyuv_use_absl_flags` 与一批只属于 Chrome 层的开关（`enable_message_center`、`enable_browser_speech_service`、`enable_extractors`、`safe_browsing_use_unrar`）。只经 buildflag 头文件生效的参数用这个办法看不出来，要靠实际编出来比体积。
7. `opt-size` 特性，Tier A：`optimize_for_size = true` 加 `v8_advanced_bigint_algorithms = false`。上游默认 `-O2`、Rust opt-level 3；打开后 C++ 换成 `-Os`、Rust 换成 opt-level `s`，去掉 `-inlinehint-threshold` 与 sized deallocation，BigInt 的多 limb 算法也随之去掉。上游把 alloc token 加固（`-fsanitize=alloc-token`）与这个参数联动，`opt-size` 打开即失去这项加固，文档里写明，由应用取舍。它不进任何预设，只求最小时与预设叠加。
8. crashpad 不在本卡交付：content 自身不依赖 `//components/crash/core/app`，默认构建不链接它，无需补丁剔除；做成可选特性 `crash-reporter` 归 0609。
9. `embed/BUILD.gn` 的依赖闭包只含 `//content/public` 与自身组件，用 `gn check` 断言闭包内无 chrome/ 目标。闭包里仍然带着一批只为浏览器服务的组件，2026-12-08 用 `gn path` 逐个定位过：UMA 与 UKM 的指标库经 Blink 的公开头与 `media/mojo/services` 进来，sync、signin 与 google_apis 经 `content/browser` 进来，policy 经网络服务进来，语言检测经 Blink platform 进来。它们都没有开关，剔除分别归 0610、0611 与 0606。`components/search`、history、bookmarks 不在闭包里。
10. `gnGen.test.js` 追加基线断言：任何特性组合生成的 `args.gn` 都包含两组常量，且不含第 3 条列出的已删除参数名。

## 三、测试

- `gnGen.test.js`：基线常量在全部特性组合快照中出现；`enable_nacl`、`use_crashpad`、`enable_safe_browsing`、`enable_service_discovery` 不出现在任何输出；按平台生效的剔除项只在自己的平台上写出；`opt-size` 的两行随特性翻转。
- `//blink_webview` 构建闭包的构成（`ninja -t commands`，30883 个目标文件，`preset-minimal,jit`）：SwiftShader 1182 个、xnnpack 1017 个、libwebrtc 1193 个、perfetto 826 个、LiteRT 349 个。PDFium 为 0，`//content` 不链接它。`nm` 检查产物无 extensions/remoting 符号，`gn check` 断言 embed 闭包无 chrome/ 依赖。

## 四、相对参考路径

- `./engine/src/extensions/buildflags/buildflags.gni:48`
- `./engine/src/remoting/remoting_enable.gni:13`
- `./engine/src/media/media_options.gni:386`
- `./engine/src/components/supervised_user/buildflags.gni:7`
- `./engine/src/net/features.gni:36`
- `./engine/src/net/BUILD.gn:1438`
- `./engine/src/components/safe_browsing/buildflags.gni:23`
- `./engine/src/components/crash/core/app/BUILD.gn:128`
- `./engine/src/build/config/BUILDCONFIG.gn:160`
- `./engine/src/build/config/dcheck_always_on.gni:25`
- `./engine/src/build/config/compiler/pgo/pgo.gni:27`
- `./engine/src/build/config/compiler/compiler.gni:101`
- `./engine/src/build/config/compiler/BUILD.gn:2789`
- `./engine/src/build/config/sanitizers/alloc_token.gni:25`
- `./engine/src/v8/gni/v8.gni:269`
- `./engine/src/BUILD.gn:91`
- `./engine/src/chrome/browser/pdf/BUILD.gn:9`
- `./engine/src/chrome/browser/ui/webui/print_preview/BUILD.gn:11`
- `./engine/src/media/audio/mac/audio_manager_mac.cc:62`
- `./engine/src/third_party/dawn/scripts/tint_overrides_with_defaults.gni:127`

## 五、验收标准与执行命令

- `./test.sh` 全绿；`bun script/gnGen.js --target aarch64-apple-darwin --features preset-minimal --dry-run` 输出含两组基线常量。
- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> blink_webview:blink_client` 编译通过且客户端能加载页面。
