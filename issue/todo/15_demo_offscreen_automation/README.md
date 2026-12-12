# P15 参考应用、离屏渲染与 AI 自动化

甄别（2026-12-12）：A 1、B 1、C 2、D 0；1504 是可先行的纯 Rust 包（先走系统 Chrome），1501/1502 要重编客户端，1506 等 10 个目标与多机。

本工期给 web0 一个真实的参考应用和一条给 AI 用的开发闭环。参考应用 `sysinfo` 是一块跨平台的系统信息面板：Rust 插件用 `sysinfo` 采样，页面用纯 JS 画，插件 SDK 的同步、异步与零拷贝都在它身上用到，10 个目标都出图。开发闭环是离屏渲染加 DevTools 协议：客户端不上屏照样出帧，一条命令启动、截图、求值、按脚本走一遍并比对基准图，AI 改完页面自己看图自检，不必开窗口、不必盯屏幕。`web0_cdp` 不依赖 SDK 与引擎，对着系统里的 Chrome 就能开发，所以没有前置依赖。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 1501 | [DevTools 远程调试与 `devtools` 特性](./1501_devtools_remote_debug.md) | 0203 |
| 1502 | [离屏渲染 `offscreen`：不上屏出帧与截图](./1502_offscreen.md) | 0203 |
| 1503 | [`web0_cdp`：DevTools 协议客户端](../../done/15_demo_offscreen_automation/1503_web0_cdp.md) | 无 |
| 1504 | [`web0-cdp run`：离屏启动与脚本化视觉测试](../../done/15_demo_offscreen_automation/1504_visual_script.md) | 1501, 1502, 1503 |
| 1505 | [参考应用 sysinfo：系统信息面板与 `sysinfo` 插件](../../done/15_demo_offscreen_automation/1505_app_sysinfo.md) | 0303, 0306 |
| 1506 | [10 个目标的出图矩阵与视觉回归](./1506_target_matrix.md) | 1504, 1505, 1406, 0803, 0903 |
| 1507 | [sysinfo 绑定层审查修订](../../done/15_demo_offscreen_automation/1507_sysinfo_bind_review.md) | 1505 |
