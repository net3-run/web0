# 2003 TRUST_WEB 到 app:// 导航收紧、插件导出级能力与 keepAlive ABI

目标包: `embed/client`, `embed/include`, `embed/plugin`, `embed/rust/core`, `crate/sdk/plugin_sys`, `crate/sdk/plugin`, `crate/sdk/plugin_derive`, `crate/builtin/tray`
目标文件: `embed/client/security.cc`, `embed/include/web0_plugin.h`, `embed/plugin/plugin_env.cc`, `crate/sdk/plugin_sys/src/lib.rs`, `crate/sdk/plugin/src/host.rs`, `crate/sdk/plugin_derive/src/sig.rs`, `crate/builtin/tray/src/lib.rs`
前置依赖: 1802, 1902, 1904

## 一、闭环目标

收口总纲第十节的三项安全与生命周期缺口。**前两项在 `issue/index.md` 第十节仍标为用户拍板事项，拍板前维持现状**；本卡先把设计、开关与验收写清，拍板后才实施：

1. `TRUST_WEB`（网页窗口）主 frame 导航回 `app://localhost` 的权限升级路径：当前默认放行。
2. `#[export(cap = "...")]` 插件导出级能力标签，使单个插件可按来源暴露最小子集。
3. `web0_pl_host_t` 的 `keep_alive_add` / `keep_alive_release` 入口：当前 `keepAlive` 只有主脚本可用的内置调用（`embed/plugin/builtin.cc` 的 `kCallerMain` 项），托盘无法声明保活。

## 二、核心设计与规范要求

1. **`TRUST_WEB → app://` 导航（待拍板，拍板前不改）**
   - 拍板为“拒绝”时：在 `embed/client/security.cc` 的 `AppNavigationThrottle::Check` 里，对 `WindowTrust::kWeb` 窗口的主 frame 与子 frame 目标 scheme 为 `app:` 一律返回 `CANCEL` 并记日志；当前实现只对 `WindowTrust::kApp` 窗口做策略检查，`kWeb` 直接 `PROCEED`。
   - 拍板为“维持放行”时：本卡删除该条，不写死分支，不用“默认拒绝 + 例外”之类的兼容层。
2. **插件导出级能力标签（可独立实施）**
   - `crate/sdk/plugin_derive/src/sig.rs` 的 `parse_export_args` 解析 `#[export(cap = "ns:act")]`（当前只接受 `js_name`、`fast`、`skip`），写入 `FnDesc` 的 `cap` 静态字段；`FnDesc` 当前没有该字段，默认空表示只需模块级 `plugin:<name>`。
   - `allow(origin, ["plugin:fs:read"])` 的解析与绑定期裁剪在 1902/1904 的 Rust 策略与注册表里统一；页面 `import ... from "web0:fs"` 时按调用来源裁剪命名空间，未授权函数不暴露，后端校验双保险拒绝 `NotAllowed`。
3. **`web0_pl_host_t` 的 keepAlive 原语（待拍板）**
   - 拍板为“加”时：在 `embed/include/web0_plugin.h` 与 `crate/sdk/plugin_sys/src/lib.rs` 增加 `keep_alive_add(env, tag)` / `keep_alive_release(env, tag)`，接入 1902 的 `lifecycle.rs` 原子保活计数；`crate/sdk/plugin` 暴露 RAII `KeepAliveGuard`。
   - `crate/builtin/tray` 在 `create` 成功、图标存活期间持有 `KeepAliveGuard`，`Tray::drop` 与 `rm` 释放；不引入 `keep_alive` 配置项。
   - 拍板为“不加”时：本节删除，托盘保活另立卡，不在 ABI 里留半成品字段。

## 三、测试

- 拍板“拒绝”后：集成测试验证 `TRUST_WEB` 窗口执行 `location.href = 'app://localhost/'` 与 `window.open('app://localhost/')` 均被取消。
- 导出级能力：单测与集成测试验证 `#[export(cap = "...")]` 按来源裁剪、越权调用返回 `NotAllowed`。
- keepAlive：集成测试验证 `tray` 创建图标后关闭全部窗口进程不退出，`rm`/`Drop` 后恢复退出流程。

## 四、相对参考路径

- `embed/client/security.cc`
- `embed/client/window_kind.h`
- `embed/include/web0_plugin.h`
- `crate/sdk/plugin_sys/src/lib.rs`
- `crate/sdk/plugin_derive/src/sig.rs`
- `crate/builtin/tray/src/lib.rs`
- `embed/plugin/builtin.cc`

## 五、验收标准与执行命令

- 拍板项各自由一个提交实现：导航收紧只改 `AppNavigationThrottle::Check`；keepAlive 只改 `web0_pl_host_t`、`FnDesc` 之外的 keepAlive 字段与 `Tray` 生命周期，不混在同一个提交里。
- 导出级能力：`FnDesc` 有 `cap` 字段，`#[export(cap = "...")]` 能编译并按来源裁剪；未授权名在绑定期不出现。
- 执行 `./test.sh` 与 `./sh/clippy.sh`，两者 0 失败。

### 甄别记录（2026-12-13）

分类 B（两项待用户拍板，一项可独立做；拍板前不能整卡认领）。

- 前提核对：`embed/client/security.cc` 的 `AppNavigationThrottle::Check` 对 `window->trust() != WindowTrust::kApp` 直接 `PROCEED`，`kWeb` 窗口确实可以导航到 `app://localhost`。`issue/index.md` 第十节第 7 条明确写“待用户拍板（1307 第 27 条 (a)）；拍板前维持放行”。keepAlive 同样写“属用户拍板事项，拍板前不写进 ABI”。
- 前提核对：`#[export]` 的 `parse_export_args` 只认 `js_name`/`fast`/`skip`，`crate/sdk/plugin_sys` 的 `FnDesc` 无 `cap` 字段；`web0_pl_host_t` 无 `keep_alive_*`；`builtin.cc` 的 `keepAlive` 只对 `kCallerMain` 开放。
- 已修：`crate/sdk/plugin_derive/src/export.rs` 实际负责展开，参数解析在 `sig.rs`，目标文件改到 `sig.rs`；托盘目标从 `mac.rs` 改为 `lib.rs` 的 `Tray::drop`（原生移除在 2101）。删掉“默认 fail-closed”的绝对表述，改为按拍板结果二选一。
- 排序：1902（grant/builtin/lifecycle 迁 Rust）与 1904（plugin_host 迁 Rust）先归档，本卡的 cap 裁剪与 keepAlive 计数才有落点；2006 的 `template/plugin` 依赖本卡的 `cap` 与 `KeepAliveGuard`。
- 与 P18/P19 重叠：1802 会改 `web0_pl_host_t`/`FnDesc` 的 ABI 形态，本卡只在其后加字段，不重复删 `struct_size`。
- 结论：保留但拆成三小项；导航收紧与 keepAlive 等拍板，导出级能力可在 1902/1904 后独立做。B 类。
