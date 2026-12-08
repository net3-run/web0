# 1305 托盘演示插件：web0:tray

目标包: web0_plugin_tray
目标文件: ./crate/builtin/tray/Cargo.toml, ./crate/builtin/tray/src/lib.rs
前置依赖: 0309, 1302

## 一、闭环目标

以独立可选的外部插件动态库交付系统托盘能力（`web0:tray`，不内置进客户端内核），演示第三方插件如何借助 `env.run_on_ui` 与不透明 GC 句柄封装平台原生 GUI/D-Bus 接口，并向页面提供纯 JS ESM 按需导入接口。

## 二、核心设计与规范要求

1. 不内置原则：客户端 `embed/` 零托盘代码，也不链接 `//chrome/browser/status_icons`；所有托盘逻辑全部封装在 `crate/builtin/tray` 动态库中，由应用按需在 `client.json` 的 `plugin_li` 中启用。
2. 纯 JS ESM 函数式接口（契合 `./skill/js.md`）：
   - 页面导入：`import { create, iconSet, menuSet, onClick, rm } from 'web0:tray'`；
   - 不透明托盘句柄 `Tray`（实现 `Resource`）：`create(opts) -> Promise<Own<Tray>>`，`rm(tray: Take<Tray>)` 显式移除并销毁托盘图标，不调用则在页面关闭或 GC 时自动移除托盘图标；
   - `iconSet(tray, rgba_or_png_buf, width, height)`：接收 0305 `Buf` / `PinnedBuf` 零拷贝传入图标像素或编码数据；
   - `menuSet(tray, item_li)`：设置简洁菜单项数组（`{ id, title, checked, enabled, separator }`）；
   - `onClick(tray, cb)`：通过 `v8::Private` 私有槽绑定点击与菜单触发回调，点击事件通过 0308 `JsChannel` 异步送回原 JS 线程。
3. 三大桌面平台原生实现（通过 1302 `env.run_on_ui` 保证主线程安全）：
   - macOS：Cocoa `NSStatusBar.systemStatusBar` + `NSStatusItem` + `NSMenu`（所有 AppKit 调用全部经 `env.run_on_ui` 投递到 UI 线程执行）；
   - Windows：隐藏消息窗口 `HWND` + `Shell_NotifyIconW` + `TrackPopupMenu`；
   - Linux（X11 / Wayland 通用）：D-Bus `org.kde.StatusNotifierItem` 协议（独立轻量 Rust D-Bus 绑定或系统库，不强依赖桌面环境特定图标库）。
4. 移动平台边界：Android 与 iOS 编译空实现并在调用 `create` 时明确返回 `Err("tray unsupported on this platform")`。
5. 通过 0309 `script/pluginBuild.js` 构建并产出 `web0.tray.js` JSDoc 存根。

## 三、测试

- 假宿主测试 `cargo test -p web0_plugin_tray`：验证菜单项结构转换、句柄释放、点击事件路由与不支持平台错误返回。
- macOS 端到端验证：页面创建托盘图标、设置菜单并模拟菜单点击回调触发 JS 函数、`rm(tray)` 与页面导航退出后状态栏图标立即消失，无孤立图标残留。

## 四、相对参考路径

- `./crate/sdk/plugin/src/lib.rs`
- `./script/pluginBuild.js`

## 五、验收标准与执行命令

- `bun script/pluginBuild.js` 构建 `plugin_tray` 通过，`cargo test -p web0_plugin_tray` 与 macOS 端到端验证通过。
