# 0902 高 DPI、输入法与系统依赖

目标包: embed
目标文件: ./embed/platform/win/window_win.h, ./embed/platform/win/window_win.cc
前置依赖: 0901

## 一、闭环目标

Windows 客户端在 Per-Monitor V2 DPI 下跨屏拖拽不错位，TSF 中文输入法候选定位正确；系统库与运行库由 GN 统一链接，插件 `.dll` 两个架构可加载。

## 二、核心设计与规范要求

1. DPI：客户端窗口带 Per-Monitor V2 上下文，`WM_DPICHANGED` 的换算在上游完成——`HWNDMessageHandler::OnDpiChanged` 读建议矩形，按 `ScreenWin::GetScaleFactorForDPI` 换算（`hwnd_message_handler.cc:2226`、`hwnd_message_handler.cc:2247`；`screen_win.h:41`、`screen_win.h:148`，`GetScreenWin()` 在 `screen_win.h:365`）；views 侧由 `DesktopWindowTreeHostWin` 承接（`desktop_window_tree_host_win.h:51`）。客户端不自己做 DIP 换算，只验证跨屏拖拽与缩放变化后的重绘。
2. 输入法：TSF 走 views 的输入法栈——`TSFBridge`（`tsf_bridge.h:32`）与 `InputMethodWinTSF`（`input_method_win_tsf.cc:35`）。验证中文候选框跟随光标、组合窗口位置、输入焦点在 views 树内切换。
3. 系统依赖：客户端由 GN 做最终链接，CRT 与系统库由 `build/config/win` 的 `runtime_library` 配置统一（`build/config/win/BUILD.gn:529`、`build/config/win/BUILD.gn:557`），没有 Rust 侧 CRT 对齐问题；插件是 `cdylib`，各带各的 CRT，经 `base::LoadNativeLibrary` 加载（0302，`base/native_library.h:73`）互不冲突。
4. 插件 `.dll`：构建目标是 `x86_64-pc-windows-msvc` 与 `aarch64-pc-windows-msvc`（0309 的模板）；端到端与 0803 同口径：同步、异步、缓冲三类函数各一例。

## 三、测试

- 主屏 100%、150%、200% 启动各一例：首帧清晰、无双重缩放。
- 100% 与 200% 双屏拖拽：窗口即时换算，内容重绘无错位。
- 中文（微软拼音）与日文各一例：候选框位置、上屏、删除。
- 插件端到端全过。

## 四、相对参考路径

- `./engine/src/ui/views/win/hwnd_message_handler.cc:2226`
- `./engine/src/ui/views/win/hwnd_message_handler.cc:2247`
- `./engine/src/ui/display/win/screen_win.h:41`
- `./engine/src/ui/display/win/screen_win.h:148`
- `./engine/src/ui/display/win/screen_win.h:365`
- `./engine/src/ui/views/widget/desktop_aura/desktop_window_tree_host_win.h:51`
- `./engine/src/ui/base/ime/win/tsf_bridge.h:32`
- `./engine/src/ui/base/ime/win/input_method_win_tsf.cc:35`
- `./engine/src/build/config/win/BUILD.gn:529`
- `./engine/src/build/config/win/BUILD.gn:557`
- `./engine/src/base/native_library.h:73`

## 五、验收标准与执行命令

- x64 与 arm64 各自 `engine/src/third_party/ninja/ninja -C engine/out/<build_key> blink_webview:blink_client` 编通；DPI、IME 与插件端到端测试全过。
