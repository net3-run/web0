# 2003 封死 TRUST_WEB 到 app:// 导航升级、插件细粒度能力标签与 keepAlive ABI

目标包: `embed/client`, `embed/include`, `embed/plugin`, `embed/rust/core`, `crate/sdk/plugin_sys`, `crate/sdk/plugin`, `crate/sdk/plugin_derive`, `crate/builtin/tray`
目标文件: `embed/client/security.cc`, `embed/include/web0_plugin.h`, `embed/plugin/plugin_env.cc`, `crate/sdk/plugin_sys/src/lib.rs`, `crate/sdk/plugin/src/host.rs`, `crate/sdk/plugin_derive/src/export.rs`, `crate/builtin/tray/src/mac.rs`
前置依赖: 1802, 1902, 1904

## 一、闭环目标

收口总纲第十节遗留的两个安全与生命周期缺口，并补齐第三方插件的能力粒度：

1. 封死 `TRUST_WEB`（网页窗口）主 frame 导航回 `app://localhost` 的权限升级路径（总纲 10.7 待拍板项）。
2. 在 `#[export(cap = "...")]` 中引入可选的插件细粒度能力标签，使单个插件可按能力向不同来源暴露最小子集（无需把读写拆成两个动态库）。
3. 在 `web0_pl_host_t` 正式补齐 `keep_alive_add` / `keep_alive_release` 宿主入口（总纲 10.6 遗留项），让 `web0:tray` 等后台插件直接声明保活。

## 二、核心设计与规范要求

1. **严禁 `TRUST_WEB` 窗口导航至 `app://` 源（fail-closed）**
   - 在 `embed/client/security.cc` 的导航拦截器中，对窗口类别为 `TRUST_WEB` 的主 frame 与子 frame 导航请求，目标 scheme 为 `app:` 一律硬拒绝（返回取消并记录错误），杜绝外部网页通过重定向跳转回应用源获取隐式 `plugin:*` 权限。
2. **第三方插件导出级能力标签（`#[export(cap = "ns:act")]`）**
   - `crate/sdk/plugin_derive/src/export.rs` 解析 `#[export(cap = "...")]`，写入 `FnDesc` 的 `cap` 静态字段（默认空指针表示只需模块级 `plugin:<name>` 授权）。
   - `allow(origin, ["plugin:fs:read"])` 在 1902/1904 的 Rust 策略与注册表中统一解析；页面 `import * from "web0:fs"` 时按调用来源授予的插件能力集合在绑定期裁剪命名空间，未授权函数不暴露且后端校验双保险拒绝。
3. **`web0_pl_host_t` 补齐 `keep_alive` 原语并接入 `web0:tray`**
   - 在 `embed/include/web0_plugin.h` 与 `crate/sdk/plugin_sys/src/lib.rs` 中新增 `keep_alive_add(env, tag)` / `keep_alive_release(env, tag)`（接入 1902 的 `lifecycle.rs` 原子保活计数）；`crate/sdk/plugin` 暴露 RAII `KeepAliveGuard`。
   - `crate/builtin/tray` 在创建系统托盘图标时持有 `KeepAliveGuard`，销毁图标时自动释放，关掉所有窗口后进程按预期保活。

## 三、测试

- 集成测试验证 `TRUST_WEB` 窗口执行 `location.href = 'app://localhost/'` 与 `window.open('app://localhost/')` 均被拦截。
- 单测与集成测试验证 `#[export(cap = "...")]` 按来源裁剪导出、越权调用拒绝 `NotAllowed`。
- 集成测试验证 `tray` 创建图标后关闭全部窗口进程不退出、销毁图标后触发正常退出流程。

## 四、相对参考路径

- `embed/client/security.cc`
- `embed/include/web0_plugin.h`
- `crate/sdk/plugin_sys/src/lib.rs`
- `crate/sdk/plugin_derive/src/export.rs`
- `crate/builtin/tray/src/mac.rs`

## 五、验收标准与执行命令

- `TRUST_WEB → app://` 导航默认硬拒绝，零放行例外。
- 插件支持函数级 `cap` 裁剪，`tray` 通过 `KeepAliveGuard` 接管保活。
- 执行 `./test.sh` 与 `./sh/clippy.sh` 全绿。
