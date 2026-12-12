# P13 窗口服务、托盘与跨平台形态

本工期在 P02（客户端内核）与 P03（插件 SDK）基础上，交付多窗口管理、无边框/透明/置顶/穿透/程序化移动、通用 UI 线程宿主服务原语，以及以 ESM 导入的内置模块 `web0:window`、可选 `web0:tray` 系统托盘演示插件和电子宠物端到端演示。拖拽由页面 pointer 事件加 `move` 完成，平台侧不维护可拖拽区域；每个平台只实现设置窗口位置的原语。所有平台均由内核显式上报能力位图，不支持的能力直接拒绝并说明原因，不悄悄降级。窗口的权限边界在 P16：每个操作先过调用者身份与能力判定，`web0:window` 的接口与电子宠物的入口方式按 P16 的应用模型设计。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 1301 | [内核窗口管理器与多线程模型](../../done/13_window_tray_host/1301_window_manager.md) | 0203, 0204 |
| 1302 | [宿主服务 ABI：窗口原语与 UI 线程投递](../../done/13_window_tray_host/1302_host_service_abi.md) | 0301, 0302, 0306, 1301 |
| 1303 | [窗口插件：web0:window 与形态预设](../../done/13_window_tray_host/1303_plugin_window.md) | 0308, 0309, 1302, 1603 |
| 1304 | [跨平台窗口形态与程序化移动](../../done/13_window_tray_host/1304_frameless_drag_platform.md) | 0801, 0901, 1301 |
| 1305 | [托盘演示插件：web0:tray](../../done/13_window_tray_host/1305_plugin_tray_demo.md) | 0309, 1302 |
| 1306 | [端到端演示：电子宠物与多窗口](../../done/13_window_tray_host/1306_demo_pet.md) | 1303, 1304, 1305, 1604 |
| 1307 | [窗口、托盘与宿主服务的审查修订](../../done/13_window_tray_host/1307_window_tray_review.md) | 1303, 1304, 1305, 0209, 0311 |
