# 1704 分层归位与 grant 桥

目标包: embed
目标文件: ./embed/client/plugin_platform.h, ./embed/client/plugin_platform.cc, ./embed/plugin/grant_table.h, ./embed/plugin/grant_table.cc, ./embed/client/browser/plugin_loader.h, ./embed/client/browser/plugin_loader.cc, ./embed/client/renderer/plugin_frame_observer.h, ./embed/client/renderer/plugin_frame_observer.cc, ./embed/plugin/plugin_context.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/builtin.h, ./embed/plugin/builtin.cc, ./embed/client/window_mgr.h, ./embed/client/window_mgr.cc, ./embed/client/host_service_ui.h, ./embed/client/host_service_ui.cc, ./embed/client/window.cc, ./embed/client/browser_main_parts.cc, ./embed/client/config.h, ./embed/client/config.cc, ./embed/plugin/test_policy.h, ./embed/plugin/test_policy.cc, ./embed/BUILD.gn
前置依赖: 1701, 1702

## 一、闭环目标

`embed/plugin` 变成纯 V8/ABI 层：它不再 include `web0/client/{cap,config,policy,security}.h`，也不再直接读 `GetConfig()`、`IsTrustedOrigin`、`IsModuleAllowed`、`AllPageCap`。客户端对插件层只暴露一个 `PluginPlatform` 接口，grant 表独立成 `plugin/grant_table`，窗口管理器只写 grant 表而不碰 `builtin.h`。`plugin_loader`、`plugin_frame_observer` 这两个浏览器/渲染器适配器从 `embed/plugin` 移到 `embed/client` 的对应目录；`test_policy.cc/h` 的八个桩随依赖收窄删除。窗口适配层的几处重复在同一张卡里收口：`WindowManager::Create/Adopt`、`HostServiceUi` 的两个 wait lambda、`Resolve`/`Allow` 的来源校验、`AddNewContents` 的手写钳制、`StartHost` 的六个 `BindRepeating` lambda。

## 二、核心设计与规范要求

1. `embed/client/plugin_platform.h` 定义中性接口（只依赖 `std::string_view`、`uint32_t`、`std::vector<std::string>`，不带 `url::Origin`/`Config`/`Policy`）：
   - `bool IsTrustedOrigin(std::string_view origin)`。
   - `bool IsModuleAllowed(std::string_view origin, std::string_view module)`。
   - `uint32_t AllCap()`、`uint32_t AppPageCap()`。
   - `std::vector<std::string> ArgLi()`。
   `plugin_platform.cc` 用 `security.h`/`policy.h`/`config.h`/`cap.h` 实现；`plugin_context.cc`、`plugin_loader.cc` 只调 `Platform()`。`plugin_context` 不再 include 四个 client 头；`GetConfig().arg_li` 改 `Platform().ArgLi()`；`IsTrustedOrigin(origin_)` 改传 `origin_.Serialize()`。
2. `embed/plugin/grant_table.h/.cc`：`Grant`、`GrantPublish`、`GrantClear`、`GrantClearWindow`、`GrantReset`、`GrantOfToken`、`GrantOfOrigin` 从 `builtin.cc` 移出，新增 `std::optional<int64_t> GrantWindowOfToken(token_hi, token_lo)` 供 1703 的同步 `self()` 使用。`window_mgr.cc` include `grant_table.h` 而不是 `builtin.h`；`builtin.h/cc` 不再包含 grant 代码。
3. 目录归位：`embed/plugin/plugin_loader.{h,cc}` → `embed/client/browser/plugin_loader.{h,cc}`；`embed/plugin/plugin_frame_observer.{h,cc}` → `embed/client/renderer/plugin_frame_observer.{h,cc}`。它们可以继续 include `plugin/builtin.h`/`plugin/plugin_context.h`，但 `embed/plugin` 不再包含 `//content`、mojo、network 的适配代码。`BUILD.gn` 的 `web0_client` sources 改路径，`plugin_host` 不再列这两个文件。
4. `test_policy.cc/h` 删除。`web0_plugin_v8_test` 不再链接八个全局桩，改为在测试文件里实现 `PluginPlatform` 的四个方法并 `SetPlatformForTest(&test_platform)`；`plugin_context` 通过 `Platform()` 取实现，测试不链接 `client/config/policy/site`。`plugin_context` 的 `check_includes` 在 1709 打开。
5. 客户端适配层同卡收口：
   - `WindowManager::Create`（`window_mgr.cc:131`）与 `Adopt`（`:179`）合并到私有 `Add(std::unique_ptr<Window>, Window* parent)`：单窗口限制、web 窗口清 cap、`OrdinaryShape`、`ShapeSupported`、`MarkWindowCreated`、id 分配、入表、父窗口挂接只写一次。`Create` 先建 `Window` 再 `LoadUrl`，`Adopt` 直接入表，二者都调 `Add`。
   - `HostServiceUi::RunWindowOp` 的两个 wait lambda（`host_service_ui.cc:561-583`、`:596-620`）合成 `BoundsDone(self, window_id, generation, cap, done)`，`kSet`/`kMove`/`kBoundsSet` 共用。
   - `HostServiceUi::Resolve`（`:197`）与 `WindowManager::Allow`（`window_mgr.cc:600`）对 main frame 的 origin 校验重复；新增 `WindowManager::CallerOf(const HostCaller&) -> WindowCaller`，一次解析 `{window_id, origin, is_host}` 并校验 `GetLastCommittedOrigin()`；`Resolve` 与 `Allow` 都只读这个结果，`Allow` 不再回读 `RenderFrameHost`。
   - `Window::AddNewContents`（`window.cc:456`）的手写 `SetToMax/SetToMin` 改 `ClampWindowSize(size, kWindowMinWidth/Height, kWindowMaxWidth/Height)`，与 `SetBoundsFromWebAPI` 共用。
   - `BrowserMainParts::StartHost` 的六个 `BindRepeating` lambda（`browser_main_parts.cc:282-360`）改一个 `PostToUi(parts, method, args...)` 模板：检查 `weak_self_`、`GetUIThreadTaskRunner()->PostTask`、`BindPostTask` 回宿主线程三件事各写一次；六个服务字段只写方法名与参数。
6. `config.cc` 的八个函数局部静态（`Holder`、`NameLock`、`NameHolder`、`AnyWindow`、`PolicyLock`、`RuleLi`、`PolicyHolder`、`Argv`）收进 `ConfigStore`/`PolicyStore` 两个对象：一个锁、一个快照读取入口；`PluginPlatform::ArgLi` 与 `GetConfig` 从 store 读，不再各自拿静态引用。
7. `BUILD.gn`：`web0_client` sources 路径更新；`plugin_context` 的 deps 去掉 `//content` 相关（它本来就只有 base/url/v8）；`web0_plugin_v8_test` 删 `test_policy` sources；新增 `client/plugin_platform.cc`、`plugin/grant_table.cc` 到 `web0_client`。1709 再把 `client_core`/`host_runtime` 抽成 source_set，本卡只保证目标能编、include 方向正确。

## 三、测试

- `web0_plugin_host_test`：`PluginPlatform` 测试实现下，`BindBuiltin` 的 trusted/module 判定与真实客户端一致；grant 表 publish/clear/window/token/origin 用例；`GrantWindowOfToken` 供 `self` 同步返回。
- `web0_plugin_v8_test`：不链接 `test_policy` 通过；`PluginPlatform` 由测试文件提供。
- `web0_client_test`：config store 的 name/policy/arg 读取；`WindowManager` `Create`/`Adopt` 两条路径结果一致；`CallerOf` 的来源校验。
- 结构：`rg -n '#include "web0/client/' embed/plugin` 只剩 `plugin_platform.h` 的 include（如果接口头放在 plugin 侧则一处都没有）；`rg -n "test_policy" embed` 为空；`rg -n "plugin_loader|plugin_frame_observer" embed/plugin` 为空。
- 命令：`bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_plugin_v8_test web0:web0_host_test`、`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

## 四、相对参考路径

- `./embed/plugin/plugin_context.cc`
- `./embed/plugin/builtin.cc`
- `./embed/client/window_mgr.cc`
- `./embed/client/host_service_ui.cc`
- `./embed/BUILD.gn`
- `./engine/src/content/public/browser/web_contents_delegate.h`

## 五、验收标准与执行命令

- `embed/plugin` 不 include 客户端头；`PluginPlatform` 是唯一桥；grant 表独立；`plugin_loader`/`plugin_frame_observer` 移到 client 侧；`test_policy` 删除。
- `Create`/`Adopt`、两个 wait lambda、`Resolve`/`Allow` 的重复、`AddNewContents` 钳制、`StartHost` 六个 lambda 各只剩一份。
- `config.cc` 的八个静态收进两个 store。
- 命令：`bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_plugin_v8_test web0:web0_host_test`、`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

### 甄别记录

- 核验成立：`plugin_context.cc` include `client/{cap,config,policy,security}.h` 并调 `IsModuleAllowed`/`IsTrustedOrigin`/`AppPageCap`/`AllCap`/`GetConfig`；`plugin_loader.cc` include `client/{cap,policy,security}.h`；`test_policy.cc` 正是这八个符号的桩；`plugin_loader`/`plugin_frame_observer` 在 `embed/plugin`，`BUILD.gn` 却把它们列进 `web0_client`。
- 核验成立：`WindowManager::Create`/`Adopt` 各 30 行重复；`HostServiceUi` 两个 wait lambda 逐字相同；`Resolve` 与 `Allow` 都校验 main frame 的 `GetLastCommittedOrigin()`；`AddNewContents` 手写 `SetToMax/SetToMin`；`StartHost` 确有六个 `BindRepeating` lambda。
- 删改：审计建议 `HostService 裸 HostUi*` 改 weak/scoped_refptr、`WindowManager`/`HostServiceUi` 统一 WeakPtr。这两条是防御式保活，`SetUi(nullptr)` + `Stop()` 已是唯一关停契约；本卡不做，避免每个投递多一次弱指针检查。
- 删改：审计把 `config` 八个静态单列，未给卡号；本卡把它作为 `PluginPlatform` 的依赖收口，避免 `plugin_platform.cc` 与 `GetConfig` 各拿一份静态。
