# 1104 iOS 回归与基准

目标包: embed, issue
目标文件: ./embed/platform/ios/test/plugin_e2e.html, ./issue/baseline_ios.md
前置依赖: 1103, 0309

## 一、闭环目标

无 JIT 构型下的 iOS 真机与模拟器回归：页面、输入、前后台生命周期、插件端到端（同步、异步、缓冲）与可选的 DrumBrake Wasm 验证，归档体积与启动基线。

## 二、核心设计与规范要求

1. 矩阵：`aarch64-apple-ios` 真机与 `aarch64-apple-ios-sim` 模拟器；主构型为 1101 探针的结论构型：`v8_enable_lite_mode = true`、无授权、无 JIT、单进程。
2. 回归项：页面渲染与滚动、多点触控、软键盘中文输入、前后台切换、横竖屏与安全区、连续启停。
3. 插件端到端：`crate/dev/plugin_example` 编两个 iOS 目标的 cdylib，经 1103 的 `script/iosFramework.js` 包 framework 进包；测试页 `plugin_e2e.html` 依次调同步函数、异步 Promise 与零拷贝缓冲三项，结果打到标准输出（0309 的客户端测试模式）由脚本比对。快速调用只验慢路径：只有 TurboFan 优化过的调用点才走快速路径，无 JIT 下永远走慢路径（0307 第 1 条）。
4. Wasm 可选验证：`v8_enable_drumbrake` 加 `v8_enable_webassembly` 构型加运行期 `--wasm-jitless`（0502 闭环；反向蕴含只在 tvOS 编译，`flag-definitions.h:2350-2355`），跑一次 Wasm 计算并用 `vmmap` 复查无 RWX 匿名映射。
5. 基线：IPA 体积、可执行文件体积、冷启动、首帧耗时、插件单次调用开销写 `./issue/baseline_ios.md`，口径对齐 1202 的基准台，与 Android、macOS 基线并列。

## 三、测试

- 真机与模拟器矩阵全部回归项通过；插件端到端三项 stdout 比对通过；`vmmap` 断言通过；DrumBrake 构型可选验证一轮。

## 四、相对参考路径

- `./engine/src/v8/src/flags/flag-definitions.h:2350-2355`
- `./engine/src/v8/gni/v8.gni:182`
- `./embed/platform/ios/test/plugin_e2e.html`
- `./issue/baseline_ios.md`

## 五、验收标准与执行命令

- 两台设备矩阵回归全绿；`baseline_ios.md` 归档，含体积、冷启动与调用开销数字；`engine/out/<build_key>` 产物可复现。
