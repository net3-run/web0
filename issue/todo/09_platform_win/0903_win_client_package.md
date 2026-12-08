# 0903 Windows 客户端打包与回归

目标包: embed
目标文件: ./embed/BUILD.gn, ./issue/baseline_win.md
前置依赖: 0902, 0309

## 一、闭环目标

Windows x64 与 arm64 上 `executable("blink_client")` 连同资源成包，`jit` 开与 `jit-baseline` 两种构型回归通过，插件端到端调通，Windows 基线数据入库。

## 二、核心设计与规范要求

1. GN 目标：`embed/BUILD.gn` 在 `is_win` 下加 `executable("blink_client")`，样板是 content_shell 的同名目标（`content/shell/BUILD.gn:752`）：`/SUBSYSTEM:WINDOWS` 与延迟加载配置（`content/shell/BUILD.gn:785-791`）、初始栈 `/STACK:0x800000`（`content/shell/BUILD.gn:795`）；`data_deps` 带 pak 与 V8 快照（`content/shell/BUILD.gn:772-774`）与 `crashpad_handler`（`content/shell/BUILD.gn:798-800`）。
2. 产物目录布局（`engine/out/<build_key>`）：`blink_client.exe`、`blink_client.pak`、`icudtl.dat`、`v8_context_snapshot.bin`、`crashpad_handler.com`；`client.json` 与插件 `.dll` 由 1203 整理进发布目录。
3. 两种构型回归：`jit` 开（默认构建 `preset-full,jit`）与 `jit-baseline`（0501，只留 Sparkplug）；`jit-baseline` 加 `wasm` 时确认命令行已带 `--wasm-jitless`。
4. 插件端到端与 0803 同口径：页面调用同步、异步、缓冲三类函数，结果打印到标准输出，脚本比对；插件 `.dll` 目标 `x86_64-pc-windows-msvc` 与 `aarch64-pc-windows-msvc`。
5. 基线登记 `./issue/baseline_win.md`：裸体积与 zstd 压缩体积、冷启动、常驻内存，两个架构 × 两种构型；口径与 0803、1004、1104 一致，汇总进 1202。

## 三、测试

- x64 与 arm64、`jit` 开与 `jit-baseline` 四组：构建、启动、页面加载、退出。
- 中文输入法与 DPI 场景在打包产物上复跑 0902 的关键用例。

## 四、相对参考路径

- `./engine/src/content/shell/BUILD.gn:752`
- `./engine/src/content/shell/BUILD.gn:772-774`
- `./engine/src/content/shell/BUILD.gn:785-791`
- `./engine/src/content/shell/BUILD.gn:795`
- `./engine/src/content/shell/BUILD.gn:798-800`
- `./engine/src/base/native_library.h:73`

## 五、验收标准与执行命令

- 四组 `engine/src/third_party/ninja/ninja -C engine/out/<build_key> blink_webview:blink_client` 全部产出；回归与插件端到端全绿；`./issue/baseline_win.md` 入库。
