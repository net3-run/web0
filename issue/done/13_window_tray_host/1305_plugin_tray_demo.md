# 1305 托盘演示插件：web0:tray

目标包: web0_plugin_tray
目标文件: ./crate/builtin/tray/Cargo.toml, ./crate/builtin/tray/src/lib.rs
前置依赖: 0309, 1302

### 实现记录

- 新建 `crate/builtin/tray`（`web0_plugin_tray`，cdylib + rlib，外部可选插件）：`src/lib.rs` 是 `#[plugin(name = "tray")]` 模块，`src/model.rs` 是托盘共享状态与菜单模型，`src/mac.rs` 是 AppKit 实现，`src/stub.rs` 是非 macOS 的空实现。依赖 objc2 0.6 / objc2-foundation 0.3 / objc2-app-kit 0.3（cargo add，default-features 关到最小，按类开 feature）。
- JS 接口：`create(opt_li) -> Promise<Tray>`（`[[OPT_TITLE, 文字]]` 数组选项，未知键忽略）、`rm(tray: Take<Tray>) -> Promise<void>`、`iconSet(id, rgba, width, height) -> Promise<void>`（`PinnedBuf` 零拷贝收 RGBA，钉住穿越 UI 往返；`pixels_of` 先在 JS 线程拷成 `Box<[u8]>`，UI 线程再拷进 `NSBitmapImageRep`，共两次）、`menuSet(id, item_li) -> Promise<void>`（`MenuOpt` 用 `#[derive(FromJs)]`，separator 只画线）、`onClick(id, cb)`（同步，回调经 0308 `JsChannel` 从 UI 线程 `emit` 回 JS，参数为菜单项 id，按钮点击给空串）。`Tray` 是 `#[resource]`，带 `id()` 方法。
- 线程纪律：所有 AppKit 调用经 `env.run_on_ui` 投 UI 线程；`Core`（`Arc` + `Mutex`）装 NSStatusItem/NSMenu 的地址、菜单行模型与回调通道；UI 闭包只做 AppKit 调用与 `channel.emit`。异步导出函数的 future 要求 `'static`，`&Tray` 与 `Buf<'_>` 这类借用参数过不了类型检查，所以 UI 类调用以托盘数字 id 点名（进程内表 `id -> Weak<Core>`，`Tray::drop` 摘表），字节用 `PinnedBuf`。
- 生命周期：`rm` 同步移除；句柄被回收或上下文关闭时 `Tray::drop` 摘表，图标自带的清扫定时器（每个图标一个，最后一个托盘移除后停）发现 JS 侧已不在就把图标从状态栏撤下。回调只经托盘通道被宿主持有，插件不在自身状态里存 JS 值。
- macOS 端到端验证（真机图标、菜单点击回调、导航退出后图标消失）需要主控起客户端，本卡交付到假宿主测试与构建产物。
- 测试：`crate/builtin/tray/tests/`（`host/mod.rs` 假宿主 + `tray.rs`），21 个用例全绿：注册、create 一次 UI 往返、选项缺省与未知键、rm 摘表与二次 rm 的 `the resource is closed`、GC 后 `the tray is gone`、iconSet 字节数错误、menuSet 转换（FromJs 全路径经 `entry::run` 探针）与分隔线归一化、menu_id 映射、onClick 挂载/替换/清除/非函数、Unsupported 平台门控（`check_support(false)` 的公共逻辑）、pixels_of 边界。测试进程以 `WEB0_TRAY_TEST_NO_UI` 让 AppKit 侧待命，假宿主照常跑 UI 任务闭包并结算 Promise。
- `cargo nextest run -p web0_plugin_tray` 21/21；`cargo clippy -p web0_plugin_tray --tests --all-targets -- -D warnings` 无告警；`bun script/pluginBuild.js --manifest-path crate/builtin/tray --out /tmp/web0_1305/plugin/tray` 产出 `libweb0_tray.dylib`（导出 `web0_plugin_main`）与 `web0.tray.js` 存根。

未做（转卡）：

- Windows（`Shell_NotifyIconW`）与 Linux（D-Bus `org.kde.StatusNotifierItem`）的原生实现，本版 `create` 在这些平台返回 `tray unsupported on this platform`；原生实现转后续卡片。
- macOS 真机端到端验证（含 16ms 时长日志的观察）归主控的客户端联调。
- onClick 的回调保活走托盘通道；SDK 未提供从借用句柄拿包装对象挂 `v8::Private` 私有槽的公开路径，若后续卡片补 SDK 接口可切到 0304 的私有槽模式。


## 一、闭环目标

以独立可选的外部插件动态库交付系统托盘能力（`web0:tray`，不内置进客户端内核），演示第三方插件如何借助 `env.run_on_ui` 与不透明 GC 句柄封装平台原生 GUI/D-Bus 接口，并向页面提供纯 JS ESM 按需导入接口。

## 二、核心设计与规范要求

1. 不内置原则：客户端 `embed/` 零托盘代码，也不链接 `//chrome/browser/status_icons`；所有托盘逻辑全部封装在 `crate/builtin/tray` 动态库中，由应用按需在启动脚本里用 `loadPlugin(['tray'])` 启用。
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
