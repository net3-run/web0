# 2003 TRUST_WEB 到 app:// 导航收紧与宿主 keepAlive ABI

目标包: `embed/client`, `embed/include`, `embed/plugin`, `crate/sdk/plugin_sys`, `crate/sdk/plugin`, `crate/builtin/tray`
目标文件: `embed/client/security.cc`, `embed/client/browser_client.cc`, `embed/client/site_loader.cc`, `embed/client/browser_main_parts.h`, `embed/client/browser_main_parts.cc`, `embed/client/host_service_ui.h`, `embed/client/host_service_ui.cc`, `embed/include/web0_plugin.h`, `embed/plugin/host_service.h`, `embed/plugin/host_service.cc`, `embed/plugin/plugin_env.cc`, `embed/plugin/plugin_host_test.cc`, `crate/sdk/plugin_sys/src/lib.rs`, `crate/sdk/plugin_sys/tests/layout.rs`, `crate/sdk/plugin_sys/tests/c/probe.c`, `crate/sdk/plugin/src/host/keep_alive.rs`, `crate/sdk/plugin/src/host/mod.rs`, `crate/sdk/plugin/src/lib.rs`, `crate/sdk/plugin_test_host/src/lib.rs`, `crate/builtin/tray/src/lib.rs`
前置依赖: 1302, 1307, 1802

## 一、闭环目标

两项安全与生命周期缺口现在都实施，不再等拍板：

1. **封死 `TRUST_WEB` 页面把顶层导航升级到 `app://localhost`。** 当前 `AppNavigationThrottle::Check` 对非 `kApp` 窗口直接 `PROCEED`，网页窗口可以把自己导航到应用站点，随后按 `app://localhost` 的隐式可信来源执行页面与模块导入。改为：网页窗口的主 frame 目标是应用站点时，不再走隐式放行，而是按窗口的 `NavPolicy` 处理（默认 `kExternal`/`kDeny`，`allow` 只能由脚本显式选择）；同时 `site_loader` 的 `app://` 响应补 `X-Frame-Options: SAMEORIGIN`，堵住远程页面把应用站点嵌进 iframe 的第二条路。
2. **按 1302 的版本化规则追加宿主表 keep-alive 入口。** `web0_pl_host_t` 在 `fast_env_of` 之后追加 `keep_alive_add` / `keep_alive_release`，ABI 升到 `0x0001000B`。宿主按上下文记账：同一个上下文加几次就要减几次，上下文关闭时自动释放它剩下的全部计数；全局从 0 变为正数时点亮 `KeepAliveSource::kTray`，回到 0 时熄灭并走现有空闲退出判定。托盘在图标创建成功后持有 `KeepAliveGuard`，`rm` 与 `Tray` 的 Drop 释放；不再依赖主脚本的 `keepAlive(true)`。

原卡的第三项（`#[export(cap = "...")]` 导出级能力）不在本卡范围：本次授权只覆盖安全姿态与 keepAlive ABI，导出级能力若仍需要，另立卡。

## 二、核心设计与规范要求

1. **网页窗口到 `app://localhost` 的导航**
   - `embed/client/security.cc` 的 `AppNavigationThrottle::Check` 在找到窗口后先判 `WindowTrust::kWeb`：目标不是应用站点（`Site::IsOrigin`）时保持原来的 `PROCEED`；目标是应用站点时跳过 `IsTrustedUrl` 与 `about:blank` 的应用窗口放行分支，直接进入与 `kApp` 相同的 `switch (window->nav())`。默认 `kExternal` 把 URL 交给系统浏览器并取消导航，`kDeny` 直接取消，`kAllow` 是脚本显式写下的决定。
   - 同一判定覆盖 `WillStartRequest` 与 `WillRedirectRequest`，重定向链只按最终目标判一次；子 frame 导航仍按原规则 `PROCEED`，由来源检查与 `X-Frame-Options` 负责。
   - `embed/client/browser_client.cc`：`OpenURL` 对 `app://localhost` 只接受站点来源的发起者，其他来源记日志并通过回调交回 `nullptr`，不创建窗口；`CreateNonNetworkNavigationURLLoaderFactory` 按 `frame_tree_node_id` 解析窗口，若该 frame 属于 `kWeb` 窗口且 scheme 是 `app`，返回空工厂，让这一跳在 loader 层也拿不到应用内容。throttle 仍是第一道，loader 是第二道。
   - `embed/client/site_loader.cc`：`app://localhost` 的所有响应（200、206、301、403、404）都带 `X-Frame-Options: SAMEORIGIN`。文件与区间响应追加到 `extra_headers`；错误与目录重定向也走同一组头，不允许某一条分支漏掉。远程来源的 iframe 因此拿不到可渲染的应用页面。

2. **宿主表 keep-alive 入口（ABI `0x0001000B`）**
   - `embed/include/web0_plugin.h`：在 `fast_env_of` 之后只追加两个字段，不改旧字段、不删旧入口：
     - `web0_pl_keep_alive_add_t`：`web0_pl_status_t (*)(web0_pl_env_t env)`
     - `web0_pl_keep_alive_release_t`：`web0_pl_status_t (*)(web0_pl_env_t env)`
   - `WEB0_PL_ABI_VERSION` 从 `0x0001000A` 升到 `0x0001000B`。1802 已删掉所有 `struct_size` 字段探测，握手只做版本与 `sizeof` 精确相等；本次同样不保留短表兼容，旧插件直接 `ERR_ABI`。
   - `embed/plugin/plugin_env.cc` 的两个包装从 `EnvContext(env)` 取 `PluginContext::host_id()`，交给 `HostService`；env 或上下文为空返回 `WEB0_PL_ERR_ARG`。

3. **按上下文记账与关闭自动释放**
   - `HostService` 增加 `std::map<uint64_t, uint32_t> keep_alive_li_`（或等价扁平表），键是上下文 id。`KeepAliveAdd` 加一，`KeepAliveRelease` 减一，减到 0 删除；未知上下文返回 `WEB0_PL_ERR_CLOSED`，多余的 release 是无操作而不是错误。
   - 每次变更后计算全局是否为空：从空变非空通知 UI “有保活来源”，从非空变空通知 UI “没有保活来源”。通知在锁外发出；锁内只改计数。
   - `UnregisterContext` 在删除上下文前把该上下文的计数一次性归零，并按全局变化通知 UI。上下文关闭、插件卸载、页面销毁都走这一处，不要求插件先配对 release。

4. **UI 侧接线**
   - `HostUi` 增加 `virtual void KeepAliveChanged(bool any) = 0`，契约是从任意线程调用；`HostServiceUi` 把它投到 UI 线程，调用 `BrowserMainParts` 提供的托盘保活回调。
   - `BrowserMainParts` 增加一条 `kTray` 的 UI 入口：`any == true` 时 `ProcessKeepAlive().Add(KeepAliveSource::kTray)`，`false` 时 `Release`，随后走现有的 `MaybeExitOnIdle`。不复制退出流程，不新开第二种退出判定；主脚本的 `kScript` 入口保持原样。

5. **Rust 侧与托盘**
   - `crate/sdk/plugin_sys/src/lib.rs`：`Host` 尾部追加同名的两个 `Option<...>` 字段，`host_check` 要求它们都在；`layout.rs` 与 `probe.c` 同步 `sizeof`/`offsetof`。
   - `crate/sdk/plugin/src/host/keep_alive.rs` 提供 `KeepAliveGuard`：构造时调用 `keep_alive_add`，Drop 调用 `keep_alive_release`；`!Send`/`!Sync`、`#[must_use]`，失败时返回 `HostError`。`host/mod.rs` 与 `lib.rs` 只做模块声明与重导出。
   - `crate/builtin/tray/src/lib.rs`：`Tray` 持有一个 `Option<KeepAliveGuard>`。`create` 在 `icon_new` 成功后创建 guard，失败则先 `icon_rm` 再返回错误；`rm` 先取出 guard，等 `icon_rm_by_id` 完成后再释放；`Drop` 直接释放 guard。上下文关闭时 guard 可能来不及 Drop，由 `HostService` 的自动释放兜底，计数不会泄漏。
   - 不引入 `keep_alive` 配置项，不加 tag/字符串参数；一个图标一个计数，多图标自然累加。

6. **不碰的边界**
   - `web0_pl_host_t` 旧字段、`web0_pl_fn_desc_t`、窗口组、消息通道、页面与插件 isolate 都不改。
   - 不把 `KeepAlive` 改成跨线程裸原子；计数在 `HostService`，UI 只收“有/没有”的边沿通知。

## 三、测试

- 导航：`web0_client_test` 或真机集成用例验证 `TRUST_WEB` 窗口执行 `location.href = 'app://localhost/'` 与 `window.open('app://localhost/')` 时被取消或外递，页面拿不到应用内容；`nav: allow` 的显式配置仍可放行。远程页面 iframe 加载 `app://localhost/` 被 `X-Frame-Options` 拒绝，`200/206/301/403/404` 各有一条响应头断言。
- keepAlive 宿主：`web0_plugin_host_test` 用假 `HostUi` 验证同一上下文 add 两次只点亮一次、release 一次仍亮、release 两次熄灭；上下文关闭自动熄灭；未知上下文返回 `ERR_CLOSED`；多余 release 不改变全局状态。
- ABI：`crate/sdk/plugin_sys/tests/layout.rs` 与 `probe.c` 对新字段对表；`abi_version` 与 `struct_size` 不等各一条拒绝用例；旧长度表返回 `ERR_ABI`。
- 托盘：`crate/builtin/tray` 集成测试验证 `create` 后关闭全部窗口进程不退出，`rm` 后恢复退出；`Drop` 与上下文关闭都不泄漏计数；`icon_new` 失败不留下保活。
- 命令：`cargo test -p web0_plugin_sys -p web0_plugin -p web0_plugin_tray -p web0_plugin_test_host`、`bun script/build.js web0:web0_client_test web0:web0_plugin_host_test web0:web0_plugin_v8_test` 后运行对应二进制、`./test.sh`、`./sh/clippy.sh`。

## 四、相对参考路径

- `embed/client/security.cc`
- `embed/client/browser_client.cc`
- `embed/client/site_loader.cc`
- `embed/client/window_kind.h`（`WindowTrust`、`NavPolicy`）
- `embed/client/lifecycle.h`（`KeepAlive`、`KeepAliveSource::kTray`）
- `embed/client/host_service_ui.h`
- `embed/plugin/host_service.h`
- `embed/plugin/host_service.cc`
- `embed/plugin/plugin_env.cc`
- `embed/include/web0_plugin.h`
- `crate/sdk/plugin_sys/src/lib.rs`
- `crate/sdk/plugin_sys/tests/layout.rs`
- `crate/sdk/plugin_sys/tests/c/probe.c`
- `crate/sdk/plugin/src/host/mod.rs`
- `crate/builtin/tray/src/lib.rs`
- `issue/done/1302_host_service_abi.md`（版本化追加规则）
- `issue/done/1307_window_tray_review.md`（导航收紧与 X-Frame-Options 的建议）

## 五、验收标准与执行命令

- `TRUST_WEB` 主 frame 到 `app://localhost` 不再有隐式 `PROCEED`；默认 NAV 取消或外递，只有显式 `allow` 放行。`app://` 的 200/206/301/403/404 响应都带 `X-Frame-Options: SAMEORIGIN`。
- `web0_pl_host_t` 只在尾部多两个入口，`WEB0_PL_ABI_VERSION` 为 `0x0001000B`，`host_check` 要求两个入口都存在；没有短表回退。
- 同一上下文 add/release 配对后全局保活回到 0；上下文关闭自动归零；托盘 `create`/`rm`/Drop 与上下文关闭四条路径的计数都不泄漏。
- 执行 `./test.sh`、`./sh/clippy.sh` 与上面的 cargo/build 命令，全部 0 失败。

### 甄别记录（2026-12-13）

- **用户已授权自主决策，安全姿态与 ABI 追加获批。** 原卡把导航收紧与 keepAlive 列为“待拍板”并写了“拍板前维持现状”，本次删除这一前提：两项都做，且不再把设计留成二选一分支。
- **核实**：`embed/client/security.cc` 的 `AppNavigationThrottle::Check` 对 `window->trust() != WindowTrust::kApp` 直接 `PROCEED`，`kWeb` 窗口主 frame 导航到 `app://localhost` 确实被隐式放行。`embed/client/site_loader.cc` 的 `File`/`Missing`/`Directory` 响应没有 `X-Frame-Options`。`embed/client/browser_client.cc` 的 `CreateNonNetworkNavigationURLLoaderFactory` 只按 scheme 注册 `app` 工厂，不检查发起来源；`OpenURL` 只对站点来源的 http(s) 外递。
- **核实**：`embed/client/lifecycle.h` 已有 `KeepAliveSource::kTray` 与 `ProcessKeepAlive()`，但 `embed/include/web0_plugin.h` 没有 `keep_alive_*`，`web0_pl_host_t` 最后一项是 `fast_env_of`，`WEB0_PL_ABI_VERSION` 为 `0x0001000A`；`embed/plugin/host_service.cc` 的 `context_li_`/`UnregisterContext` 是现成的上下文关闭收口点。
- **核实**：`crate/builtin/tray/src/lib.rs` 的 `Tray` 只有 `core` 与 `id`，没有保活；`Drop` 与 `rm` 通过 `removed` 原子保证图标只移除一次，正好可以挂一次性的 `KeepAliveGuard`。
- **分类 B**：涉及 C++/GN 与 Rust ABI 双侧，本机 macOS 增量构建可验证；旧 ABI 插件与测试假宿主会因 `host_check` 变严而失败，这是 1802“无兼容负担”后的预期，测试宿主与布局探针随卡更新。
- **改写**：原卡第三项 `#[export(cap = "...")]` 从本卡移除，本卡只覆盖已获批的两项；目标文件补 `host_service.{h,cc}`、`plugin_env.cc`、`web0_plugin.h`、`plugin_sys`、`tray`，并补 `host_service_ui`、`browser_main_parts` 作为 UI 保活边沿的落点；`FnDesc.cap` 与 `plugin_derive` 不再出现。
- **依赖**：1302 定下“只追加、版本号精确相等”的规则；1307 给出导航收紧与 `X-Frame-Options` 的建议；1802 已删掉兼容探测，因此本次只追加字段并升版，不写短表分支。3 张前置卡都已归档。

### 实现记录（2026-12-13）

- **导航收紧已落地**：`AppNavigationThrottle::Check` 在 `IsInMainFrame` 之后先判 `WindowTrust::kWeb`，目标为应用站点时直接走 `switch (window->nav())`（默认 `kExternal` 外递 / `kDeny` 取消，只有脚本显式 `allow` 放行）；`WillStartRequest` 与 `WillRedirectRequest` 共用该判定，子 frame 仍 `PROCEED`。`browser_client.cc` 的 `CreateNonNetworkNavigationURLLoaderFactory` 改为 fail-closed：解析不到窗口、或 `kWeb` 窗口且 `nav() != kAllow` 时返回空工厂；该工厂只用于导航，子资源走 `RegisterNonNetworkSubresourceURLLoaderFactories` 的来源检查。`OpenURL` 对 `app://` 只接受站点来源的发起者，其余记 WARNING 并交回 `nullptr`。
- **X-Frame-Options 已落地**：`site_loader.cc` 对 200/206（文件与区间）、301 目录重定向、403/404、405 全部带 `X-Frame-Options: SAMEORIGIN`；`AncestorThrottle` 逐级祖先做同源检查，远程 iframe 与嵌套的 app iframe 都被拦下，子资源请求不受影响。
- **keepAlive ABI 已落地**：`web0_pl_host_t` 在 `fast_env_of` 之后追加 `keep_alive_add` / `keep_alive_release`，`WEB0_PL_ABI_VERSION` 为 `0x0001000B`，`host_check` 要求两者都在，短表直接 `ERR_ABI`。`plugin_sys` 的 `Host` 尾部同序追加，`layout.rs` 与 `probe.c` 对表。
- **记账与边沿**：`HostService` 用 `std::map<uint64_t, uint32_t>` 按上下文计数；add 加一、release 减一、减到零删键，未知上下文 `ERR_CLOSED`，多余 release 无操作；`UnregisterContext` 在关闭前清零该上下文的计数。
- **第一版把边沿值带出锁外投递，审查判定为 P1 并已修**：`KeepAliveChanged` 不再携带布尔值，`HostService::AnyKeepAlive()` 由 UI 线程在 `KeepAliveTrayOnUi` 里现取；并发交错（关闭上下文与另一端 add 竞争）不会再把过期的 `false` 投给 UI 而提前 `MaybeExitOnIdle`，反向的“永远点亮、无法退出”也一并消除。
- **托盘持有保活**：`crate/sdk/plugin/src/host/keep_alive.rs` 新增 `KeepAliveGuard`（构造 add、Drop release、`!Send/!Sync`、`must_use`）；`Tray` 在 `icon_new` 成功后持有，`rm` 在 `icon_rm_by_id` 完成后释放，`Drop` 由字段兜底。`app/pet/main.js` 删除 `keepAlive(true)`，保活完全来自托盘。
- **验证**：`./test.sh` bun 149 pass / nextest 323 pass；`./sh/clippy.sh` 0；`web0_plugin_host_test` 135、`web0_client_test` 12、`web0_plugin_v8_test` 26 全过；`cargo test -p web0_plugin_tray -p web0_plugin_test_host` 22 过；`bun script/builtinDoc.js --check` ok；`bun patch.js --check` 26/26；`gn check` 头依赖 OK。
- **未做**：托盘“关窗不退出 / rm 后恢复退出”的进程级用例没有 GUI 驱动，未伪造；`create` 的 `icon_new` 失败路径在测试宿主没有注入点，代码路径本身不产生计数；loader 对显式 `nav: allow` 仍放行，这是“throttle 第一道、loader 第二道”的解释，若要求连显式 allow 也拿不到应用内容，删掉该条件即可。
