# 0403 Tier A 网络与 V8 原生 GN 开关

目标包: script, patch
目标文件: ./script/featureTable.js, ./embed/client/runtime_flags.cc, ./patch/wasmTrim.js, ./patch/websocketTrim.js
前置依赖: 0105, 0401

## 一、闭环目标

接入网络压缩、WebSocket 与 V8 执行层的原生开关，写准 `jit`/`wasm` 的上游推导链：生成器只写源头参数 `v8_enable_lite_mode`，`v8_jitless` 与 Sparkplug/Maglev/TurboFan 全部由上游推导；无 TurboFan 而开 `wasm` 时补 DrumBrake，并在运行期显式传 `--wasm-jitless`。`wasm` 与 `websocket` 关闭都不能只靠参数，本卡补上两个配套补丁。

## 二、核心设计与规范要求

1. `jit` 映射只写 `v8_enable_lite_mode = !feat("jit")`，其余交给上游推导：
   - `v8_jitless` 默认等于 `v8_enable_lite_mode`；`v8_enable_sparkplug = !v8_jitless`；`v8_enable_turbofan = !v8_enable_lite_mode`；`v8_enable_maglev = v8_enable_turbofan` 且限 CPU 白名单。
   - 生成器禁止输出这四个派生参数：它们由 `lite_mode`/`jitless` 单点推导，显式写会冻结推导，并与 0501 对 `v8_enable_turbofan` 的覆盖叠加冲突。
2. `wasm`：`v8_enable_webassembly` 上游默认 `!v8_enable_lite_mode`；无 TurboFan（`jit` 关或 0501 的 `jit-baseline`）而开 `wasm` 时必须同时写 `v8_enable_drumbrake = true`，否则两条 GN 断言失败——lite mode 无 interpreter mode 一条，webassembly 无 turbofan 无 drumbrake 一条。0105 的自动补 drumbrake 逻辑以本卡参数名为准。
   - `v8_enable_webassembly = false` 不能单独用（2026-12-08 实测）：V8 随之不编译 WebAssembly 的 JS 胶水，`WasmModuleCompilation` 等类的定义随之消失，Blink 却无条件引用它们，链接报未定义符号。引用点在 `core/loader/modulescript/module_script_loader` 与 `bindings/core/v8` 的 `script_streamer`、`v8_wasm_response_extensions`、`use_counter_callback`。`patch/wasmTrim.js` 用 `wrapGuard` 把这些引用包进 `V8_ENABLE_WEBASSEMBLY`（V8 自己的预处理宏，随参数定义），`script_streamer_test.cc` 的 wasm 用例同样包住。
3. 运行期：`jitless → wasm_jitless` 的自动 implication 只在 tvOS 编进二进制，iOS 与桌面不会自动启用。`BLINK_WV_JIT` 关且 `BLINK_WV_WASM` 开时，`embed/client/runtime_flags.cc` 向 V8 命令行显式追加 `--wasm-jitless`；不传则 `WasmEngine::SyncCompile` 直接报 "Wasm code generation disallowed in jitless mode"。
4. `intl-icu` → `v8_enable_i18n_support`；`temporal` → `v8_enable_temporal_support`。Temporal 是隐藏的 ICU 依赖：关 `intl-icu` 而开 `temporal` 时 zoneinfo64.res 被烘进二进制，该组合的代价记入 `featureTable.js` 注释；蕴含表按 index.md 保持不动。
5. `websocket` → `enable_websockets`，只关 //net 的 WebSocket 传输实现；Blink `modules/websockets` 无条件编译，页面 API 仍在，彻底剔除属 Tier C，不在本卡。参数同样不能单独用（2026-12-08 实测）：`net/BUILD.gn:1969` 只在开关为真时才编 `server/` 下的 13 个文件，`net::HttpServer` 随之消失，而 `content/browser` 无条件编入的 DevTools HTTP 处理器（`content/browser/BUILD.gn:817`）整个建立在它上面，链接报一族未定义符号。`devtools` 特性只裁前端资源（0606），解不开这条依赖。`patch/websocketTrim.js` 把 `server/` 这 13 个文件挪到开关之外：它们不读 `ENABLE_WEBSOCKETS` 构建标志，挪出去之后 `//net` 的 WebSocket 传输实现照样随开关消失。
6. `brotli`/`zstd` → `disable_brotli_filter = !feat("brotli")`、`disable_zstd_filter = !feat("zstd")`，反向映射，上游按留下不编的滤波器命名。
7. 以上六条映射已落地在 `featureTable.js`，逐条经真实的 `gn gen` 与 `gn args --list` 核实（2026-12-08）。V8 的其余开关保持上游默认：`v8_use_perfetto`、`v8_enable_promise_hooks` 一类是调试与性能特性，构建闭包的变化不到 5 个目标文件；`v8_advanced_bigint_algorithms` 是体积开关，归 0401 的 `opt-size`。

## 三、测试

- `gnGen.test.js`：`jit` 关的快照只含 `v8_enable_lite_mode = true` 与 wasm/DrumBrake 联动，不含四个派生参数；`jit` 关 + `wasm` 开出现 `v8_enable_drumbrake = true`；`jit` 开 + `wasm` 开不出现 drumbrake。
- macOS 编 `(jit 关, wasm 关)` 与 `(jit 关, wasm 开)`：前者 `typeof WebAssembly === "undefined"`；后者手动去掉 `--wasm-jitless` 注入复现 Wasm 编译报错，传入后计算正常且进程无 RWX 匿名映射。
- `wasm` 关闭的构建链接通过，页面里 `typeof WebAssembly === "undefined"`；开启时流式编译的模块脚本照常加载。
- `websocket` 关闭的构建链接通过；websocket、brotli、zstd 各开与各关一组，验证 WS 连接行为与响应解压差异。

## 四、相对参考路径

- `./engine/src/v8/gni/v8.gni:116`
- `./engine/src/v8/BUILD.gn:497`
- `./engine/src/v8/BUILD.gn:7117`
- `./engine/src/third_party/blink/renderer/bindings/core/v8/script_streamer.cc:1880`
- `./engine/src/v8/BUILD.gn:730`
- `./engine/src/v8/BUILD.gn:737`
- `./engine/src/v8/gni/v8.gni:373`
- `./engine/src/v8/gni/v8.gni:375`
- `./engine/src/v8/gni/v8.gni:396`
- `./engine/src/v8/gni/v8.gni:398`
- `./engine/src/v8/src/flags/flag-definitions.h:2355`
- `./engine/src/v8/src/wasm/wasm-engine.cc:656`
- `./engine/src/v8/gni/v8.gni:61`
- `./engine/src/v8/gni/v8.gni:70`
- `./engine/src/v8/BUILD.gn:7551`
- `./engine/src/net/features.gni:16`
- `./engine/src/net/features.gni:25`
- `./engine/src/net/features.gni:29`
- `./engine/src/third_party/blink/renderer/modules/BUILD.gn:166`
- `./engine/src/net/BUILD.gn:1969`
- `./engine/src/content/browser/BUILD.gn:817`

## 五、验收标准与执行命令

- `bun patch.js --check` 通过，wasmTrim 与 websocketTrim 的规则全部处于同一状态；特性组合编出的客户端满足 JS 能力探针矩阵预期，`bun test script/` 与 `./test.sh` 通过。
