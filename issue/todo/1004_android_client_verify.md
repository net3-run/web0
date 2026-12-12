# 1004 Android 回归与基准

目标包: embed, issue
目标文件: ./crate/dev/plugin_example/test/plugin_e2e.html, ./issue/baseline_android.md
前置依赖: 1003, 0309

## 一、闭环目标

Android arm64 真机与 x86_64 模拟器上完成客户端回归（页面渲染、输入、生命周期）与插件端到端（同步、异步、缓冲），归档体积与启动基线。Android 允许 JIT，`jit` 开的默认构建是主测构型。

## 二、核心设计与规范要求

1. 矩阵：真机 arm64 走 SurfaceControl 直连路径，模拟器 x86_64 走 GLES 兜底路径，各跑一遍；构型用默认的 `preset-full,jit`。无 `jit` 档不是 Android 的交付构型，只作 0502 闭环的旁证。
2. 回归项：页面渲染与滚动、多点触控、软键盘中文输入、返回键、前后台切换、横竖屏、连续启停无僵死。
3. 插件端到端：`crate/dev/plugin_example` 编两个 Android 目标的 cdylib（`aarch64-linux-android`、`x86_64-linux-android`），随 1003 的 APK 进 `lib/<abi>/`；测试页只有一份，放 `crate/dev/plugin_example/test/plugin_e2e.html`，1104 复用同一份，不再各写一份。页面依次调同步函数、`async fn`（Promise）与零拷贝缓冲三项，结果打到控制台；用 0203 的 `--test <启动脚本>`（页面控制台转标准输出）由脚本比对。
4. 基线：APK 体积、`libclient.so` 体积、冷启动、首帧耗时、插件单次调用开销写 `./issue/baseline_android.md`，口径对齐 1202 的基准台；与 macOS 基线并列给出差值。

## 三、测试

- 真机与模拟器矩阵全部回归项通过；插件端到端三项 stdout 比对通过。
- `jit` 开构型下确认有 TurboFan（`v8_enable_lite_mode = false` 与 `v8_enable_turbofan = true` 在 `args.gn` 里，快速调用在 Android 上可走快速路径，与 1104 的慢路径对照）。

## 四、相对参考路径

- `./engine/src/content/shell/android/BUILD.gn:225`
- `./crate/dev/plugin_example/src/lib.rs`
- `./crate/dev/plugin_example/test/plugin_e2e.html`
- `./issue/baseline_android.md`

## 五、验收标准与执行命令

- 本机（macOS）没有 A 段：Android 构建只能在 Linux 主机（`build/config/BUILDCONFIG.gn:263`），设备矩阵更要真机与模拟器。
- Linux 主机与设备（人工/CI）：两台设备矩阵回归全绿；`baseline_android.md` 归档，含体积、冷启动与调用开销数字。

### 甄别记录（2026-12-12）

- 分类 **B**：回归、插件端到端与基线都要 Android 设备与模拟器，构建还要 Linux 主机；本机没有 A 段。
- 前提核对：卡面把测试页放在 `embed/platform/android/test/plugin_e2e.html`，与 1104 的 `embed/platform/ios/test/plugin_e2e.html` 是同一份内容的两份拷贝；改成 `crate/dev/plugin_example/test/plugin_e2e.html` 一份，两个平台卡共用（`./skill/js.md` 的去重原则）。
- 前提核对：「0309 的客户端测试模式」不存在：0309 只有假宿主与插件工程模板，客户端测试模式是 0203 的 `--test <启动脚本>`（`embed/client/config.cc:334-352`），页面控制台转标准输出；已改。
- 前提核对：`crate/dev/plugin_example` 已有同步函数、`async fn`、缓冲与快速调用计数器（`src/lib.rs`），三类调用不用另写夹具；页面只负责调与打日志。
- 修订：目标文件换成共享测试页；`jit` 的 TurboFan 检查写成 `args.gn` 的两个具体参数；验收标明 Linux 主机与设备的人工/CI 性质。
- 顺序：`plugin_e2e.html` 随 1003 的 APK 一起上真机；两份基线（真机、模拟器）在回归通过后归档。
