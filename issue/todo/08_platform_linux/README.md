# P08 Linux 客户端

本工期交付 Linux（x86_64 / arm64）客户端：客户端自己的顶层窗口经 `views::Widget` 承载与 Ozone 平台选择（X11 默认，Wayland 会话经 XWayland）、dmabuf 加 Dawn Vulkan 渲染与 `software-gpu` 兜底、`dbus`/`udev`/`gio` 三个原子特性的可选化与降级行为，以及客户端成包、两种 JIT 构型回归与插件端到端。

| 编号 | 主题 | 前置依赖 |
|---|---|---|
| 0801 | [Linux 窗口与 Ozone 平台](./0801_linux_window_ozone.md) | 0203, 0503 |
| 0802 | [dbus、udev 与 gio 可选化](./0802_linux_loop_deps.md) | 0801 |
| 0803 | [Linux 客户端打包与回归](./0803_linux_client_package.md) | 0802, 0309 |
