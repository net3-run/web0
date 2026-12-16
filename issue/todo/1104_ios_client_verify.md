# 1104 iOS 回归与基准

目标包: embed, issue
目标文件: ./crate/dev/plugin_example/test/plugin_e2e.html, ./issue/baseline_ios.md
前置依赖: 1103, 0309

## 一、闭环目标

无 JIT 构型下的 iOS 真机与模拟器回归：页面、输入、前后台生命周期、插件端到端（同步、异步、缓冲）与可选的 DrumBrake Wasm 验证，归档体积与启动基线。

## 二、核心设计与规范要求

1. 矩阵：`aarch64-apple-ios` 真机与 `aarch64-apple-ios-sim` 模拟器；主构型为 1101 探针的结论构型：`v8_enable_lite_mode = true`、无授权、无 JIT、单进程。
2. 回归项：页面渲染与滚动、多点触控、软键盘中文输入、前后台切换、横竖屏与安全区、连续启停。
3. 插件端到端：`crate/dev/plugin_example` 编两个 iOS 目标的 cdylib，经 1103 的 `script/iosFramework.js` 包 framework 进包；测试页与 1004 共用一份 `crate/dev/plugin_example/test/plugin_e2e.html`，不各写一份。页面依次调同步函数、`async fn`（Promise）与零拷贝缓冲三项，结果打到控制台；用 0203 的 `--test <启动脚本>`（页面控制台转标准输出）由脚本比对。快速调用只验慢路径：只有 TurboFan 优化过的调用点才走快速路径，无 JIT 下永远走慢路径（0307 第 1 条）。
4. Wasm 可选验证：`v8_enable_drumbrake` 加 `v8_enable_webassembly` 构型加运行期 `--wasm-jitless`（0502 闭环；反向蕴含只在 tvOS 编译，`flag-definitions.h:2373-2378`），跑一次 Wasm 计算并用 `vmmap` 复查无 RWX 匿名映射。
5. 基线：IPA 体积、可执行文件体积、冷启动、首帧耗时、插件单次调用开销写 `./issue/baseline_ios.md`，口径对齐 1202 的基准台，与 Android、macOS 基线并列。

## 三、测试

- 模拟器（本机可做）：回归项与插件端到端三项全部通过，`--test` 的 stdout 比对绿。
- 真机（B 段）：同上，加 `vmmap` 断言与横竖屏、安全区。
- DrumBrake 构型（B 段）：可选验证一轮，`vmmap` 复查。

## 四、相对参考路径

- `./engine/src/v8/src/flags/flag-definitions.h:2373-2378`
- `./engine/src/v8/gni/v8.gni:182`
- `./crate/dev/plugin_example/src/lib.rs`
- `./crate/dev/plugin_example/test/plugin_e2e.html`
- `./issue/baseline_ios.md`

## 五、验收标准与执行命令

- 本机：iOS 模拟器目标组包后跑回归与插件端到端，`baseline_ios.md` 的模拟器行归档。
- 真机（人工，B 段）：矩阵回归全绿，`baseline_ios.md` 的真机行归档；`engine/out/<build_key>` 产物可复现。

### 甄别记录（2026-12-12）

- 分类 **B**（模拟器回归本机可做，真机与基线要设备）：模拟器包与回归能在本机 Xcode 27.2 上跑；真机、`vmmap` 与真机基线要设备。
- 前提核对：卡面把测试页放在 `embed/platform/ios/test/plugin_e2e.html`，与 1004 的 Android 版重复；改成 `crate/dev/plugin_example/test/plugin_e2e.html` 一份，两卡共用。
- 前提核对：「0309 的客户端测试模式」不存在，客户端测试模式是 0203 的 `--test <启动脚本>`；已改。
- 前提核对：`v8/gni/v8.gni:182` 的 `!use_blink` 只是上游默认；生成器在 `jit` 关闭时写 `v8_enable_lite_mode = true`（`script/lib/featureTable.js` 的 `jit` 条目 `{ name: 'v8_enable_lite_mode', neg: true }`），而 iOS 拒绝 `jit`（`is_ios_ban`），所以 iOS 产物必然是无 JIT 构型，不靠手工加参数。
- 修订：目标文件换成共享测试页；验收拆「本机模拟器」「真机人工」；基线分模拟器与真机两行。
- 顺序：模拟器回归随 1102/1103 的模拟器包先跑，真机随 1103 的签名一起；DrumBrake 可选构型最后。
