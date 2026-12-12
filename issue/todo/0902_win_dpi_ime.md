# 0902 高 DPI、输入法与系统依赖

目标包: embed
目标文件: ./embed/platform/win/window_win.h, ./embed/platform/win/window_win.cc
前置依赖: 0901

## 一、闭环目标

Windows 客户端在 Per-Monitor V2 DPI 下跨屏拖拽不错位，TSF 中文输入法候选定位正确；系统库与运行库由 GN 统一链接，插件 `.dll` 两个架构可加载。

## 二、核心设计与规范要求

1. DPI 是上游做好的：browser 进程启动时 `content/browser/browser_main_runner_impl.cc:98` 调 `base::win::EnableHighDPISupport()`（`base/win/win_util.cc:1069`，Win10 1703 起走 `DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2`），`WM_DPICHANGED` 的换算在 `HWNDMessageHandler::OnDpiChanged`（`ui/views/win/hwnd_message_handler.cc:2226`）里读建议矩形、按 `ScreenWin::GetScaleFactorForDPI`（`:2247`、`ui/display/win/screen_win.h:148`）换算，views 侧由 `DesktopWindowTreeHostWin`（`ui/views/widget/desktop_aura/desktop_window_tree_host_win.h:51`）承接。客户端不写 DPI 上下文、不做 DIP 换算，只验跨屏拖拽与缩放变化后的重绘。
2. 输入法也是上游的栈：`content/browser/browser_main_runner_impl.cc:100` 的 `ui::ScopedOleInitializer` 把 OLE 起在消息泵之前，TSF 才有 `TSFBridge`（`ui/base/ime/win/tsf_bridge.h:32`）与 `InputMethodWinTSF`（`ui/base/ime/win/input_method_win_tsf.cc:35`）。本卡只验中文候选框跟随光标、组合窗口位置、焦点在 views 树内切换；不实现输入法。
3. 系统依赖：客户端由 GN 做最终链接，CRT 由 `build/config/win/BUILD.gn:532` 的 `config("default_crt")` 统一——非组件构建走 `static_crt`（`:546`）。插件是 `cdylib`，默认动态 CRT（`/MD`，要 `vcruntime140.dll`）；两者在加载时不冲突，跨 ABI 的内存各归各自所有（`embed/include/web0_plugin.h` 的缓冲所有权），本卡只验 `.dll` 能加载、三类函数能调；插件要不要 `crt-static` 由 0309 的模板决定，不在本卡改。
4. 插件 `.dll`：构建目标是 `x86_64-pc-windows-msvc` 与 `aarch64-pc-windows-msvc`（0309 已归档的模板）；宿主的文件名规则是 `<exe 目录>/plugin/<模块名>/web0_<模块名>.dll`（`embed/plugin/plugin_host.cc:434`，Windows 分支没有 `lib` 前缀）。端到端与 0803 同口径：同步、异步、缓冲三类函数各一例，页面控制台经 `--test <启动脚本>` 转标准输出由脚本比对。
5. 命令行编码：`embed/client/config.cc` 的 `IS_WIN` 分支（`:25`、`:153`、`:172`、`:385`）在本卡第一次编过并验一遍中文路径与 `/name` 前缀；0901 已把它编进构建，这里只补行为验证。

## 三、测试

- 主屏 100%、150%、200% 启动各一例：首帧清晰、无双重缩放。
- 100% 与 200% 双屏拖拽：窗口即时换算，内容重绘无错位。
- 中文（微软拼音）与日文各一例：候选框位置、上屏、删除。
- 插件端到端全过；中文路径的启动脚本与 `--test` 写法各一例。

## 四、相对参考路径

- `./engine/src/content/browser/browser_main_runner_impl.cc:98`
- `./engine/src/content/browser/browser_main_runner_impl.cc:100`
- `./engine/src/base/win/win_util.cc:1069`
- `./engine/src/ui/views/win/hwnd_message_handler.cc:2226`
- `./engine/src/ui/views/win/hwnd_message_handler.cc:2247`
- `./engine/src/ui/display/win/screen_win.h:41`
- `./engine/src/ui/display/win/screen_win.h:148`
- `./engine/src/ui/display/win/screen_win.h:365`
- `./engine/src/ui/views/widget/desktop_aura/desktop_window_tree_host_win.h:51`
- `./engine/src/ui/base/ime/win/tsf_bridge.h:32`
- `./engine/src/ui/base/ime/win/input_method_win_tsf.cc:35`
- `./engine/src/build/config/win/BUILD.gn:532`
- `./engine/src/build/config/win/BUILD.gn:546`
- `./engine/src/base/native_library.h:73`
- `./embed/plugin/plugin_host.cc:434`
- `./embed/client/config.cc:385`

## 五、验收标准与执行命令

- Windows 主机：`engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0`（x64 与 arm64）编通。
- 人工：三档 DPI、双屏拖拽、中文与日文 IME、插件端到端全过；结论回填本卡。

### 甄别记录（2026-12-12）

- 分类 **B**：DPI、IME 与 `.dll` 加载都只能在 Windows 上跑；本机 `gn gen` 到 Windows 目标停在缺 `WINDOWSSDKDIR`。
- 前提核对：卡面把 DPI 与 TSF 当成本卡要写的东西，实际两件都是上游做好的——`browser_main_runner_impl.cc:98` 调 `EnableHighDPISupport()`，`:100` 起 `ScopedOleInitializer`；本卡从「实现」改成「验证」，目标文件仍是 0901 的那两个文件（形态里的 DPI 行为在这一层验）。
- 前提核对：插件文件名是 `web0_<模块>.dll`（`plugin_host.cc:434` 的 Windows 分支），不是 `libweb0_*`，卡面只写了「`.dll`」；端到端的测试模式是 0203 的 `--test <启动脚本>`，不是 0309（0309 只有假宿主与工程模板）。
- 前提核对：`build/config/win/BUILD.gn:532` 是 `config("default_crt")`、`:546` 是 `static_crt`（原写 529/557，529 是注释、557 在 `release_crt` 里）；`config.cc` 的 Windows 分支行号有效。
- 修订：删掉「客户端带 Per-Monitor V2 上下文」的写法（改成上游事实）；补插件文件名规则、`--test` 与中文命令行；验收只留 Windows 主机与人工步骤。
- 顺序：随 0901 的首次 Windows 构建一起编过 `config.cc` 的 Windows 分支，再做三档 DPI 与 IME；arm64 冒烟在 0903。
