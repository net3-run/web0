# 0803 Linux 客户端打包与回归

目标包: embed
目标文件: ./embed/BUILD.gn, ./issue/baseline_linux.md
前置依赖: 0802, 0309

## 一、闭环目标

Linux x86_64 上 `executable("web0")` 连同资源成包，`jit` 开与 `jit-baseline` 两种构型回归通过，插件 `.so` 端到端调通，Linux 基线数据入库；arm64 的产物由同一套 GN 在 arm64 主机或交叉工具链上出，归 CI。

## 二、核心设计与规范要求

1. GN 目标：`embed/BUILD.gn` 现在只有 `if (is_mac) { mac_app_bundle("web0") } else { group("web0") }`（文件末尾），Linux 分支把占位的 group 换成 `executable("web0")`，样板是 content_shell 的同名目标（`content/shell/BUILD.gn:752`）：`sources = [ "client/main.cc" ]`，`deps` 至少 `:web0_client`、`//base`、`//content/public/app`、`//sandbox`；`data_deps` 带 `:pak` 与 `//tools/v8_context_snapshot`（`content/shell/BUILD.gn:772-774`）。崩溃上报是可选特性，不照抄 content_shell 的无条件写法：`web0_crash_reporter` 开着时才 `data_deps += [ "//components/crash/core/app:chrome_crashpad_handler" ]`（`content/shell/BUILD.gn:801-802` 是无条件版本，0609 已把它改成特性），默认不带。
2. 资源：`repack("pak")` 已在 `embed/BUILD.gn` 里产出 `web0.pak`，Linux 上它落在 `$root_out_dir`，与可执行文件同目录；`icudtl.dat` 由 `//third_party/icu:icudata`（`third_party/icu/BUILD.gn:434`）产出，V8 快照由 `//tools/v8_context_snapshot`（`tools/v8_context_snapshot/BUILD.gn:50`）产出。客户端按 `DIR_ASSETS` 找 pak（`embed/client/content_main_delegate.cc:41-51` 的 `PakPath`），与 content_shell 一致。
3. 产物目录布局（`engine/out/<build_key>`）：`web0`、`web0.pak`、`icudtl.dat`、`v8_context_snapshot.bin`，开 `crash-reporter` 时多一个 `chrome_crashpad_handler`。插件不放这里：宿主按 `<exe 目录>/plugin/<模块名>/libweb0_<模块名>.so` 找（`embed/plugin/plugin_host.cc:445`），发布目录由 1203 整理，本卡只验这个布局。
4. AppImage 或压缩包只给思路：目录即产物的 `tar.zst` 一条命令可做；自解压与桌面集成不进本卡验收。`linux_symbols` 之类的官方构建产物不跟。
5. 两种构型回归：`jit` 开（默认构建 `preset-full,jit`）与 `jit-baseline`（0501，只留 Sparkplug）；`jit-baseline` 加 `wasm` 时确认命令行已带 `--wasm-jitless`（0502 的结论）。
6. 插件端到端：插件 `.so` 的构建目标是 `x86_64-unknown-linux-gnu` 与 `aarch64-unknown-linux-gnu`（0309 已归档的模板与 `script/pluginNew.js`），宿主经 `base::LoadNativeLibrary` 加载（0302，`base/native_library.h:73`）。端到端用 `--test <启动脚本>`（0203 的测试模式，页面控制台转到标准输出）：脚本调 `loadPlugin` 加载 `libweb0_example.so`，页面调同步、异步、缓冲三类函数，脚本比对 stdout。
7. 基线登记 `./issue/baseline_linux.md`：裸体积与 zstd 压缩体积、冷启动，x86_64 的两种构型；arm64 一行由 CI 补。口径与 0903、1004、1104 的基线文件一致，汇总进 1202。

## 三、测试

- x86_64 的 `jit` 与 `jit-baseline` 两组：构建、启动、页面加载、退出；arm64 同两组由 CI 跑。
- 插件端到端三类函数全过；插件加载失败的报错路径（路径不存在、ABI 主版本不符）各一例。
- `ldd` 依赖审计沿用 0802 的口径。

## 四、相对参考路径

- `./engine/src/content/shell/BUILD.gn:752`
- `./engine/src/content/shell/BUILD.gn:772-774`
- `./engine/src/content/shell/BUILD.gn:801-802`
- `./engine/src/third_party/icu/BUILD.gn:434`
- `./engine/src/tools/v8_context_snapshot/BUILD.gn:50`
- `./engine/src/base/native_library.h:73`
- `./embed/plugin/plugin_host.cc`（`PathOf`：插件库的路径布局）
- `./embed/client/content_main_delegate.cc:41-51`

## 五、验收标准与执行命令

- Linux x86_64 主机：`bun script/build.js --features preset-full,jit` 与 `--features preset-full,jit-baseline` 各编一次，`engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 出 `web0`。
- 人工/CI：两组回归与插件端到端全绿；arm64 两组在 arm64 主机或容器里跑同一命令；`./issue/baseline_linux.md` 入库。

### 甄别记录（2026-12-12）

- 分类 **B**：Linux 可执行、两种构型回归与插件端到端都只在 Linux 主机上能跑；本机（macOS）连 `gn gen` 到 Linux 目标都停在缺 sysroot（实测 `build/config/sysroot.gni:60`），没有 A 段。
- 前提核对：`embed/BUILD.gn` 的结构与卡面不同——mac 是 `mac_app_bundle("web0")`，非 mac 是 `group("web0")` 占位（`deps = [ ":web0_buildflags" ]`），所以本卡第一件事是把占位换成 `executable("web0")`，不是「在 is_linux 下加一个目标」。
- 前提核对：卡面把 crashpad 当无条件产物，与 0609 冲突——`crash-reporter` 是默认关的 Core 特性，只有 `web0_crash_reporter` 开着才链接 `//components/crash/core/app:chrome_crashpad_handler`；产物清单已改成条件项。
- 前提核对：插件布局不是「插件 .so 放发布目录」这么笼统，宿主按 `<exe>/plugin/<模块>/libweb0_<模块>.so` 找（`plugin_host.cc:445`），测试就按这个路径放。
- 前提核对：端到端的「客户端测试模式」是 0203 的 `--test <启动脚本>`（`embed/client/config.cc:334-352`），页面控制台转标准输出；0309 只有假宿主与工程模板，没有测试模式，卡面引用已改。
- 修订：删掉 arm64 的「本卡四组」验收（本机做不了，改 CI）；补占位 group 的替换、crashpad 条件、插件布局与 `--test` 命令；基线只要求 x86_64 两种构型，arm64 由 CI 补行。
- 顺序：先改 `embed/BUILD.gn` 与产物布局，在 Linux 容器里编出 `web0` 并跑 `--test` 插件页；两种构型与基线随后；arm64 与 1203 的发布目录一起收尾。
