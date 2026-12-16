# 2006 收口内核内置模块与官方插件边界，补齐 web0:app 路径/深链原语

目标包: `issue`, `embed/plugin`, `embed/client`, `template/plugin`
目标文件: `issue/index.md`, `embed/plugin/builtin.cc`, `embed/client/host/runtime_app.cc`, `embed/client/host/runtime_app_event.cc`, `embed/client/browser_main_parts.cc`, `embed/platform/mac/application_mac.mm`, `embed/platform/mac/Info.plist`, `template/plugin/src/lib.rs`
前置依赖: 2003

## 一、闭环目标

把 **Core Builtin（只 `web0:app` 与 `web0:window`）** 与 **Official Plugins（`crate/builtin/*`）** 的边界写进 `issue/index.md`，并只给 `web0:app` 补两项内核级原语；其余能力一律独立 Rust 插件。现状：`web0:app` 已有 `arg_li`、`app_dir`、`exe_dir`、`name`、`version`、`keepAlive`、`exit`、`on`、`off`、`loadPlugin`、`allow`，其中 `app_dir` 是站点根（入口脚本目录），不是 OS 应用数据目录；没有 `dir(kind)`，也没有 `open_url` 深链事件。

## 二、核心设计与规范要求

1. **分层红线写进 `issue/index.md`**
   - Core Builtin：仅 `web0:app` 与 `web0:window`，只收强耦合 `//content` 生命周期、窗口树、启动参数与 OS 应用级入口事件（`before_quit`、`window_all_closed`、`open_url`、标准应用目录）。
   - Official Plugins：`crate/builtin/tray`、`shortcut`、`dialog`、`store`、`fs` 等全部独立插件，按需 `loadPlugin`，不进默认闭包。
2. **`web0:app` 的两个最小原语**
   - 标准路径：`dir(kind)` 只接受 `DATA`/`CACHE`/`CONFIG`/`TEMP` 四个数值常量，按应用 `name` 计算，同步返回字符串；与现有 `app_dir`（站点根）语义分开，不要复用同一个名字。实现落在 `embed/client/host/runtime_app.cc` 的 `AppExportOf` 导出表（`kEntryLi` 加一行函数导出）与取值分支，能力行加进 `embed/plugin/builtin.cc` 的 app 能力表（`kCallerMain`）；数值常量对 JS 的暴露方式照 `web0:window` 的 `MODE_*` 常量先例（1703 的内置绑定）。平台路径用 `base::PathService` 现有键拼应用名，macOS：DATA=`~/Library/Application Support/<name>`、CACHE=`~/Library/Caches/<name>`、CONFIG 与 DATA 同域、TEMP=系统临时目录下的 `<name>`；目录不预建，`dir` 只算路径。
   - 深链：macOS `application:openURLs:`、Windows/Linux 二次实例的命令行 URL 接到 `web0:app` 的 `on("open_url", cb)`，只派发给主脚本；没有第二套事件名。
3. **`template/plugin` 对齐 P18–P20**
   - `template/plugin/src/lib.rs` 示范 `PinnedBuf`、`KeepAliveGuard` 与 `plugin_test_host` 骨架；`KeepAliveGuard` 以 2003 的落地形态为准，不先写占位属性。`#[export(cap = "...")]` 不在 2003 范围，等导出级能力单独定稿后再补。

## 三、测试

- `web0:app` 的 `dir(kind)` 四类路径格式与非法 kind 拒绝；`app_dir` 与 `dir(DATA)` 不同。
- macOS 自定义协议 URL 触发 `on("open_url")`，主脚本收到；页面收不到。
- `template/plugin` 独立 `cargo test` 通过。

## 四、相对参考路径

- `issue/index.md`
- `embed/plugin/builtin.cc`
- `embed/plugin/plugin_context.cc`
- `embed/client/browser_main_parts.cc`
- `embed/platform/mac/application_mac.mm`
- `template/plugin/src/lib.rs`

## 五、验收标准与执行命令

- `issue/index.md` 有 Core Builtin / Official Plugins 两张清单与判定规则。
- `web0:app` 的 `dir(kind)` 与 `open_url` 可用；`app_dir` 语义不变且文档写明区别。
- 执行 `./test.sh`、`cargo test --manifest-path template/plugin/Cargo.toml` 与 `./sh/clippy.sh`，均 0 失败。

### 甄别记录（2026-12-13）

分类 B（app 原语可独立做，模板部分被 2003 的 keepAlive ABI 与内置模块边界阻塞；目标文件与命名需改写）。

- 前提核对：`embed/plugin/builtin.cc` 的 `kAppExportLi` 已有 `app_dir`/`exe_dir`/`name`/`version`/`keepAlive`/`exit`/`on`/`off`/`loadPlugin`/`allow`，无 `dir`；`config.cc` 的 `AppDir()` 返回 `GetConfig().entry_dir`，是站点根，不是 DATA/CACHE/CONFIG/TEMP。`application_mac.mm` 无 `openURLs`；全仓无 `open_url`。
- 前提核对：`issue/index.md` 第 118 行只说明 `web0:window`/`web0:app` 是内置模块、`crate/builtin/tray` 是可选插件，没有 Core/Official 两张清单；本卡补的是清单与判定规则。
- 已修：目标文件从 `embed/rust/core/src/builtin.rs`（原 1902 的落点，已撤销）改到 `embed/plugin/builtin.cc` + `plugin_context.cc`；模板目标从 `Cargo.toml` 改到 `src/lib.rs`；明确 `dir(kind)` 与 `app_dir` 的命名冲突，不能把 `app_dir` 改成四类目录。
- 排序：2003（`KeepAliveGuard` 与宿主 keepAlive ABI 定稿）→ 本卡的模板部分；`dir(kind)` 与 `open_url` 可先做。
- 与 P18/P19 重叠：原 1902 迁 `builtin.cc` 到 Rust 已撤销，`builtin.cc` 留在 C++，`dir(kind)` 的导出表与取值分支只有这一份，不会出现 C++/Rust 双份。
- 结论：保留但拆成“分层文档 + app 原语 + 模板”三块，B 类。
- **本机阻塞点（2026-12-13）**：依赖 2003 的宿主 keepAlive ABI 与 Core/Official 内置模块边界设计；`#[export(cap = "...")]` 已不在 2003 范围，模板的 cap 示范需另立卡或等边界设计定稿，当前只能先做 `dir(kind)`、`open_url` 与两张清单。
- **甄别补记（2026-12-13 第二轮，派工前修订）**：1806/1808 已把宿主运行时拆分，卡面旧符号 `kAppExportLi` 与 `plugin_context.cc` 取值分支已不存在：`web0:app` 的导出表现在是 `embed/client/host/runtime_app.cc` 的 `Runtime::AppExportOf`（`kEntryLi`，`app_dir`/`exe_dir`/`on`/`off` 都在这），app 能力行仍在 `embed/plugin/builtin.cc`（`kCallerMain` 行 112-126），app 事件投递在 `embed/client/host/runtime_app_event.cc` 与 `browser_main_parts.cc` 的 `AppEvents::Deliver`。据此改写目标文件与 `dir(kind)` 实现落点；`open_url` 走 `AppEvents` 只发主脚本。2003 已归档，本卡可认领；本机先做 macOS 平台钩子（`application:openURLs:`），Windows/Linux 二次实例留给对应平台卡。端到端触发深链优先用 `open -a <app> <scheme-url>` 定向投递，不改系统 scheme 注册；只有定向投递走不通才在 `embed/platform/mac/Info.plist` 加 `CFBundleURLTypes` 并在报告里写明。
- **审查补记（2026-12-13，审查回灌定案）**：已知限制与边界裁定三条。一、`open_url` 的 OS 解析按 index.md 三.11 分层规则下沉 `embed/platform/` 接口（mac 实现放 `embed/platform/mac/`，非 mac 平台空实现随 GN 选文件），`embed/client/` 不写平台条件编译；`DIR_APP_DATA` 是 mac/iOS 独有键，不能在 `runtime_app.cc` 无条件引用。二、冷启动深链在 handler 挂上（`WillRunMainMessageLoop`）前到达会静默丢弃，属已知限制写进 README；启动期排队补投不在本卡，需要时另立卡。三、无排队的 URL 订阅前到达同样丢弃（`AppEvents` 单 sink 无缓冲），同上一条口径。模板的 `plugin_test_host` 示范须落在 `tests/` 真代码，不接受散文骨架。
