# 0903 Windows 客户端打包与回归

目标包: embed
目标文件: ./embed/BUILD.gn, ./issue/baseline_win.md
前置依赖: 0902, 0309

## 一、闭环目标

Windows x64 上 `executable("web0")` 连同资源成包，`jit` 开与 `jit-baseline` 两种构型回归通过，插件端到端调通，Windows 基线数据入库；arm64 的产物由同一套 GN 在 Windows 主机上出，归 CI。

## 二、核心设计与规范要求

1. GN 目标：`embed/BUILD.gn` 现在只有 `if (is_mac) { mac_app_bundle("web0") } else { group("web0") }`，Windows 分支把占位的 group 换成 `executable("web0")`，样板是 content_shell 的同名目标（`content/shell/BUILD.gn:752`）：`sources = [ "client/main.cc" ]`，`configs -= [ "//build/config/win:console" ]` 加 `configs += [ "//build/config/win:windowed" ]`（`:785-791`），`ldflags = [ "/STACK:0x800000" ]`（`:795`），`deps` 至少 `:web0_client`、`//base`、`//content/public/app`、`//sandbox`、`//build/win:default_exe_manifest`。
2. 资源与崩溃上报：`data_deps` 带 `:pak` 与 `//tools/v8_context_snapshot`（`content/shell/BUILD.gn:772-774`）。崩溃上报是可选特性：只有 `web0_crash_reporter` 开着才 `data_deps += [ "//third_party/crashpad/crashpad/handler:crashpad_handler" ]`（content_shell 的 `:798-800` 是无条件版本，0609 已把它改成特性），产物是 `crashpad_handler.exe`；`crashpad_handler.com` 是 `:260-280` 的控制台变体，客户端不带。
3. 产物目录布局（`engine/out/<build_key>`）：`web0.exe`、`web0.pak`、`icudtl.dat`、`v8_context_snapshot.bin`，开 `crash-reporter` 时多一个 `crashpad_handler.exe`。插件不放这里：宿主按 `<exe 目录>/plugin/<模块名>/web0_<模块名>.dll` 找（`embed/plugin/plugin_host.cc:434`），发布目录由 1203 整理，本卡只验这个布局。
4. 两种构型回归：`jit` 开（默认构建 `preset-full,jit`）与 `jit-baseline`（0501，只留 Sparkplug）；`jit-baseline` 加 `wasm` 时确认命令行已带 `--wasm-jitless`（0502 的结论）。
5. 插件端到端与 0803 同口径：插件 `.dll` 目标 `x86_64-pc-windows-msvc` 与 `aarch64-pc-windows-msvc`（0309 已归档的模板），页面调同步、异步、缓冲三类函数，页面控制台经 `--test <启动脚本>`（0203 的测试模式）转标准输出，脚本比对。
6. 基线登记 `./issue/baseline_win.md`：裸体积与 zstd 压缩体积、冷启动、常驻内存，x64 的两种构型；arm64 一行由 CI 补。口径与 0803、1004、1104 一致，汇总进 1202。

## 三、测试

- x64 的 `jit` 与 `jit-baseline` 两组：构建、启动、页面加载、退出；arm64 同两组由 CI 跑。
- 中文输入法与 DPI 场景在打包产物上复跑 0902 的关键用例。
- 插件端到端三类函数全过；插件加载失败的报错路径各一例。

## 四、相对参考路径

- `./engine/src/content/shell/BUILD.gn:752`
- `./engine/src/content/shell/BUILD.gn:772-774`
- `./engine/src/content/shell/BUILD.gn:785-791`
- `./engine/src/content/shell/BUILD.gn:795`
- `./engine/src/content/shell/BUILD.gn:798-800`
- `./engine/src/third_party/crashpad/crashpad/handler/BUILD.gn:260-280`
- `./engine/src/base/native_library.h:73`
- `./embed/plugin/plugin_host.cc:434`

## 五、验收标准与执行命令

- Windows x64 主机：`bun script/build.js --features preset-full,jit` 与 `--features preset-full,jit-baseline` 各编一次，`engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 出 `web0.exe`。
- 人工/CI：两组回归与插件端到端全绿；arm64 两组由 CI 跑；`./issue/baseline_win.md` 入库。

### 甄别记录（2026-12-12）

- 分类 **B**：Windows 可执行、两种构型与插件端到端只在 Windows 主机上能跑；本机 `gn gen` 到 `target_os="win"` 停在缺 `WINDOWSSDKDIR`（实测），没有 A 段。
- 前提核对：`embed/BUILD.gn` 的 Windows 分支还不存在，非 mac 走到 `group("web0")` 占位（`deps = [ ":web0_buildflags" ]`），本卡第一件事是把占位换成 `executable("web0")`。
- 前提核对：卡面把 crashpad 当无条件产物，与 0609 冲突——`crash-reporter` 默认关，只有 `web0_crash_reporter` 开着才链 `crashpad_handler`；而且产物是 `crashpad_handler.exe`，`crashpad_handler.com` 是 `crashpad_handler_console` 的控制台变体（`third_party/crashpad/crashpad/handler/BUILD.gn:260-280`），已改。
- 前提核对：插件文件名是 `web0_<模块>.dll`（`plugin_host.cc:434`）；端到端的测试模式是 0203 的 `--test <启动脚本>`，不是 0309。
- 修订：删掉 arm64 的本机四组验收（改 CI）；补占位 group 的替换、crashpad 条件与正确产物名、插件布局、`--test` 命令；基线只要求 x64 两种构型，arm64 由 CI 补行。
- 顺序：先改 `embed/BUILD.gn`，在 Windows 主机上出 `web0.exe` 并跑 `--test` 插件页；两种构型与基线随后；arm64 与 1203 的发布目录一起收尾。
