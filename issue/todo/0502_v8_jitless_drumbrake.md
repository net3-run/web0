# 0502 无 JIT 纯 Ignition 与 DrumBrake Wasm 闭环

目标包: embed, script
目标文件: ./script/gnGen.test.js
前置依赖: 0403

### 甄别记录

2026-12-12 甄别。分类 C（需全量重编）：两档构型与内存映射检查都要实编运行。

- 前提核对：iPhoneOS 只设 `v8_enable_lite_mode = !use_blink`，tvOS 才设 lite/drumbrake/webassembly/turbofan；`--wasm-jitless` 是实验 flag，`wasm_jitless → jitless`，反向 implication 在 `#ifdef V8_OS_TVOS` 内；`v8_drumbrake_bounds_checks` 的默认是平台表达式；`wasm-engine.cc` 的报错文案未变。
- 已修：卡面「0403 已在 `runtime_flags.cc` 注入该 flag」不成立：`embed/client/runtime_flags.cc` 不存在，注入未落地。落点统一为 `embed/client/runtime_flag.cc` 的 `AppendRuntimeFlag`（0403 建并调用），本卡只做闭合验证，避免两卡改同一处。
- 已修：`v8_enable_webassembly = true` 在 lite mode 下确要显式写，但 `script/lib/featureTable.js` 的 `wasm` 已在开时写该参数、关时写 false；本卡不重复写，只在 `gnGen.test.js` 固化两档快照。
- 已修：四、参考路径去行号按符号定位；验收给出两档 build key 与页面探针，内存映射检查用 `vmmap <pid> | rg rwx`。
- 结论：内容过期已修（前提成立）。

## 一、闭环目标

验证无 `jit` + `wasm` 组合在无 JIT 平台的完整闭环：编译期由 `featureTable.js` 显式写 DrumBrake 与 WebAssembly 两个参数，运行期由 `runtime_flag.cc` 显式传 `--wasm-jitless`，本卡把两档快照与运行结果固化。"自动设"只在 tvOS 成立，桌面与 iOS 都要自己写。

## 二、核心设计与规范要求

1. 无 `jit` 开 `wasm` 时必须显式写两个参数：`v8_enable_drumbrake = true` 与 `v8_enable_webassembly = true`。DrumBrake 不隐含 WebAssembly，而后者上游默认 `!v8_enable_lite_mode`，lite mode 下为 false——只设 drumbrake 会得到"解释器编了但 wasm 没编"。tvOS 分支就是两个都显式设的先例。
2. "自动设"的范围核实：`target_platform == "iphoneos"` 只设 `v8_enable_lite_mode = !use_blink`，不设 drumbrake；tvOS 分支才显式设 lite_mode、drumbrake、webassembly 与 `turbofan = false`。桌面与 iOS 嵌入构建不能依赖任何自动行为。
3. `v8_drumbrake_bounds_checks` 不强设：上游默认是平台表达式（win sanitizer、非主流平台、非 x64/arm64、非 clang、组件构建等条件取 true），生成器保持默认，不覆盖成 true。
4. 平台约束：drumbrake+webassembly 要求 `is_drumbrake_supported`（x64/arm64/riscv64、win/linux/mac/ios target_os、pointer compression），不满足则 GN 断言失败；jitless 还有总断言——要么 JIT 三层与 Wasm 全关，要么进入 Wasm interpreter mode，否则 gn gen 失败。
5. 运行期 flag 是 `--wasm-jitless`（实验特性，只有编入 DrumBrake 才存在，否则是 readonly false）。`wasm_jitless → jitless` 是自动 implication；反向 `jitless → wasm_jitless` 只在 tvOS，iOS 上不传则 `WasmEngine::SyncCompile` 报 "Wasm code generation disallowed in jitless mode"。注入由 0403 的 `embed/client/runtime_flag.cc` 落地，本卡只做闭合验证并固化快照。`wasm_jitless` 的两条 `DEFINE_NEG_IMPLICATION` 会把 `--wasm-lazy-compilation` 与 `--wasm-tier-up` 关掉，不额外传这两个 flag。
6. 无 `jit` 关 `wasm`：`v8_enable_webassembly` 默认 false，wasm/Liftoff/Turboshaft Wasm 相源码零编入，`WebAssembly` 全局对象不存在。

## 三、测试

- macOS 编 `(no-jit, no-wasm)` 与 `(no-jit, wasm)` 两档跑客户端：前者 `typeof WebAssembly === "undefined"`；后者 Wasm 计算正常且进程无 RWX 匿名 JIT 映射；手动去掉 `--wasm-jitless` 注入复现编译报错并核对报错文案。
- `gnGen.test.js`：无 `jit` + `wasm` 快照同时含 `v8_enable_drumbrake` 与 `v8_enable_webassembly`；不含 `v8_drumbrake_bounds_checks`。

## 四、相对参考路径

- `./engine/src/v8/gni/v8.gni`（`v8_enable_lite_mode` 的 iPhoneOS/tvOS 分支、`v8_enable_drumbrake`、`v8_enable_webassembly` 的默认、`v8_drumbrake_bounds_checks`、`is_drumbrake_supported` 与两条断言）
- `./engine/src/v8/BUILD.gn`（`v8_jitless` 与 Sparkplug 的推导、wasm 源的条件块）
- `./engine/src/v8/src/flags/flag-definitions.h`（`wasm_jitless`、`jitless` 的 implication 与 tvOS 分支、`DEFINE_NEG_IMPLICATION`）
- `./engine/src/v8/src/wasm/wasm-engine.cc`（`SyncCompile` 的 jitless 报错）

## 五、验收标准与执行命令

- `./test.sh` 全绿；`gnGen.test.js` 固化的无 `jit` + `wasm` 快照同时含 `v8_enable_drumbrake` 与 `v8_enable_webassembly`，不含 `v8_drumbrake_bounds_checks`。
- 实编两档 `(no-jit, no-wasm)` 与 `(no-jit, wasm)`：前者 `typeof WebAssembly === "undefined"`；后者 Wasm 计算正常，`vmmap <pid> | rg rwx` 无匿名可执行区。
- 手动去掉 `--wasm-jitless` 注入复现 `Wasm code generation disallowed in jitless mode`，核对文案与 `wasm-engine.cc` 一致。
