# 1004 Android 回归与基准

目标包: embed, issue
目标文件: ./embed/platform/android/test/plugin_e2e.html, ./issue/baseline_android.md
前置依赖: 1003, 0309

## 一、闭环目标

Android arm64 真机与 x86_64 模拟器上完成客户端回归（页面渲染、输入、生命周期）与插件端到端（同步、异步、缓冲），归档体积与启动基线。Android 允许 JIT，`jit` 开的默认构建是主测构型。

## 二、核心设计与规范要求

1. 矩阵：真机 arm64 走 SurfaceControl 直连路径，模拟器 x86_64 走 `ANativeWindow`/GLES 兜底路径，各跑一遍；构型用默认的 `preset-full,jit`。无 `jit` 档不是 Android 的交付构型，只作 0502 闭环的旁证。
2. 回归项：页面渲染与滚动、多点触控、软键盘中文输入、返回键、前后台切换、横竖屏、连续启停无僵死。
3. 插件端到端：`crate/dev/plugin_example` 编两个 Android 目标的 cdylib，随 1003 的 APK 进 `lib/<abi>/`；测试页 `plugin_e2e.html` 依次调同步函数、异步 Promise 与零拷贝缓冲三项，结果打到标准输出（0309 的客户端测试模式）由脚本比对。
4. 基线：APK 体积、`libclient.so` 体积、冷启动、首帧耗时、插件单次调用开销写 `./issue/baseline_android.md`，口径对齐 1202 的基准台；与 macOS 基线并列给出差值。

## 三、测试

- 真机与模拟器矩阵全部回归项通过；插件端到端三项 stdout 比对通过；`jit` 开构型下确认有 TurboFan（快速调用在 Android 上可走快速路径，与 1104 的慢路径对照）。

## 四、相对参考路径

- `./engine/src/content/shell/android/BUILD.gn:225`
- `./embed/platform/android/test/plugin_e2e.html`
- `./issue/baseline_android.md`

## 五、验收标准与执行命令

- 两台设备矩阵回归全绿；`baseline_android.md` 归档，含体积、冷启动与调用开销数字。
