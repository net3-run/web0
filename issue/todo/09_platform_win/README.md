# P09 Windows 客户端

本工期交付 Windows（x64 / arm64）客户端：客户端自己的顶层窗口经 `views::Widget`（`DesktopWindowTreeHostWin`）承载、DirectComposition + Dawn D3D11 渲染、透明与圆角分档、Per-Monitor V2 高 DPI 与 TSF 输入法、GN 统一链接的系统依赖，以及客户端成包、两种 JIT 构型回归与插件端到端。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 0901 | [Windows 窗口与 DirectComposition](./0901_win_window_dcomp.md) | 0203, 0503 |
| 0902 | [高 DPI、输入法与系统依赖](./0902_win_dpi_ime.md) | 0901 |
| 0903 | [Windows 客户端打包与回归](./0903_win_client_package.md) | 0902, 0309 |
