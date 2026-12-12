# 2006 收口内核内置模块与官方插件边界，补齐 web0:app 路径/深链原语

目标包: `issue`, `embed/rust/core`, `embed/plugin`, `embed/client`, `template/plugin`
目标文件: `issue/index.md`, `embed/rust/core/src/builtin.rs`, `embed/client/browser_main_parts.cc`, `embed/platform/mac/application_mac.mm`, `template/plugin/Cargo.toml`
前置依赖: 1902, 2003

## 一、闭环目标

随着真实桌面/移动应用落地，如果不提前在架构上划清 **Core Builtin（进客户端内核）** 与 **Official Plugins（放 `crate/builtin/*`，按需打包）** 的边界，客户端内核会迅速膨胀成第二个 Electron。本卡在架构总纲中固化分层红线，同时在 `web0:app` 中补齐仅内核能提供的两项最小原语（跨平台标准应用路径与深链/自定义协议唤起事件），其余能力一律走独立 Rust 插件。

## 二、核心设计与规范要求

1. **在 `issue/index.md` 固化“最小内核 vs 官方插件”分层红线**
   - **Core Builtin（仅 `web0:app` 与 `web0:window`）**：只收录强耦合 `//content` 生命周期、窗口树、进程启动参数与 OS 应用级入口事件（`before_quit`、`window_all_closed`、`open_url` 深链、标准应用数据/缓存目录）的原语。
   - **Official Plugins（`crate/builtin/*`，零内核耦合）**：托盘（`tray`）、全局快捷键（`shortcut`）、原生对话框（`dialog`）、原子 KV/配置存储（`store`）、受控文件系统（`fs`）全部作为独立 Rust 插件按需引入，不进客户端默认体积闭包。
2. **补齐 `web0:app` 的最小应用原语**
   - **标准路径查询**：在 `web0:app` 提供 `dir(kind)`（仅返回 `DATA` / `CACHE` / `CONFIG` / `TEMP` 四类跨平台标准目录，基于应用 `name` 计算，纯只读数据同步返回）。
   - **深链 / 自定义 URL Scheme 唤起事件**：在平台层（macOS `application:openURLs:`、Win/Linux 二次实例命令行参数转发）接入 `web0:app` 的 `on("open_url", cb)` 事件，仅派发给主脚本。
3. **对齐官方插件模板（`template/plugin`）**
   - 更新 `template/plugin` 示范 `#[export(cap = "...")]`、零拷贝缓冲、`KeepAliveGuard` 与 `plugin_test_host` 测试骨架，使后续所有 `crate/builtin/*` 与第三方插件开箱即符合 P18–P20 规范。

## 三、测试

- 单元测试覆盖 `web0:app` `dir(kind)` 在四类路径常量上的返回格式与非法参数拒绝。
- 集成测试验证 macOS/命令行触发自定义协议 URL 时主脚本准确收到 `open_url` 事件。
- 验证 `template/plugin` 模板独立执行 `cargo test` 全绿。

## 四、相对参考路径

- `issue/index.md`
- `embed/plugin/builtin.cc`
- `embed/client/browser_main_parts.cc`
- `embed/platform/mac/application_mac.mm`
- `crate/builtin/tray/Cargo.toml`

## 五、验收标准与执行命令

- `issue/index.md` 明确写入 Core Builtin 与 Official Plugins 分层红线。
- `web0:app` 补齐 `dir(kind)` 与 `open_url` 深链事件，`template/plugin` 同步升级。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。
