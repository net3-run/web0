# 0803 Linux 客户端打包与回归

目标包: embed
目标文件: ./embed/BUILD.gn, ./issue/baseline_linux.md
前置依赖: 0802, 0309

## 一、闭环目标

Linux x86_64 与 arm64 上 `executable("blink_client")` 连同资源成包，`jit` 开与 `jit-baseline` 两种构型回归通过，插件 `.so` 端到端调通，Linux 基线数据入库。

## 二、核心设计与规范要求

1. GN 目标：`embed/BUILD.gn` 在 `is_linux` 下加 `executable("blink_client")`，样板是 content_shell 的同名目标（`content/shell/BUILD.gn:752`）：`data_deps` 带 pak 与 `//tools/v8_context_snapshot`（`content/shell/BUILD.gn:772-774`），崩溃上报带 `chrome_crashpad_handler`（`content/shell/BUILD.gn:801-802`）。资源整合成一个 pak（`content/shell/BUILD.gn:612`）加 `icudtl.dat`（`third_party/icu/BUILD.gn:434`）与 V8 快照（`tools/v8_context_snapshot/BUILD.gn:50`）。
2. 产物目录布局（`engine/out/<build_key>`）：`blink_client`、`blink_client.pak`、`icudtl.dat`、`v8_context_snapshot.bin`、`chrome_crashpad_handler`；`client.json` 与插件 `.so` 由 1203 整理进发布目录。
3. AppImage 或压缩包只给思路：目录即产物的 `tar.zst` 一条命令可做；自解压与桌面集成不进本卡验收。
4. 两种构型回归：`jit` 开（默认构建 `preset-full,jit`，Sparkplug + Maglev + TurboFan）与 `jit-baseline`（0501，只留 Sparkplug）；`jit-baseline` 加 `wasm` 时确认命令行已带 `--wasm-jitless`（0502 的结论）。
5. 插件端到端：插件 `.so` 的构建目标是 `x86_64-unknown-linux-gnu` 与 `aarch64-unknown-linux-gnu`（0309 的模板与 `script/pluginNew.js`），宿主经 `base::LoadNativeLibrary` 加载（0302，`base/native_library.h:73`）。端到端用 0203 的测试模式：页面调用插件同步、异步、缓冲三类函数，结果打印到标准输出，脚本比对。
6. 基线登记 `./issue/baseline_linux.md`：裸体积与 zstd 压缩体积、冷启动，两个架构 × 两种构型；口径与 0903、1004、1104 的基线文件一致，汇总进 1202。

## 三、测试

- x86_64 与 arm64、`jit` 开与 `jit-baseline` 四组：构建、启动、页面加载、退出。
- 插件端到端三类函数全过；插件加载失败的报错路径（路径不存在、ABI 主版本不符）各一例。
- `ldd` 依赖审计沿用 0802 的口径。

## 四、相对参考路径

- `./engine/src/content/shell/BUILD.gn:612`
- `./engine/src/content/shell/BUILD.gn:752`
- `./engine/src/content/shell/BUILD.gn:772-774`
- `./engine/src/content/shell/BUILD.gn:801-802`
- `./engine/src/third_party/icu/BUILD.gn:434`
- `./engine/src/tools/v8_context_snapshot/BUILD.gn:50`
- `./engine/src/base/native_library.h:73`

## 五、验收标准与执行命令

- `bun script/build.js --features preset-full,jit` 与 `--features preset-full,jit-baseline` 在 x86_64 与 arm64 各编出客户端：`engine/src/third_party/ninja/ninja -C engine/out/<build_key> blink_webview:blink_client`。
- 四组回归与插件端到端全绿；`./issue/baseline_linux.md` 入库。
