# 1703 主脚本复用 PluginContext::BindBuiltin，删 HostWindow 双实现

目标包: embed
目标文件: ./embed/client/host/runtime.h, ./embed/client/host/runtime.cc, ./embed/client/host/module_loader.h, ./embed/client/host/module_loader.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_context.cc, ./embed/plugin/host_service.h, ./embed/plugin/host_service.cc, ./embed/plugin/builtin.h, ./embed/plugin/builtin.cc, ./embed/plugin/plugin_host_test.cc, ./embed/client/browser_main_parts.cc
前置依赖: 1701, 1702

## 一、闭环目标

主脚本的 `web0:window` 与页面走同一个 `PluginContext::BindBuiltin`/`BuiltinCall`：模块对象来自同一张内置表，调用、Promise 槽、事件订阅、host 消息订阅都用同一套上下文状态。`Runtime::HostWindowOpCallback`、`HostWindowLi()`、`HostRuntimeOf()`、`HostWindow` 及其 call/msg/event 表、`WakeHostWindow`/`DrainHostWindow`、`DeliverHostWindowEvent`/`DeliverHostMessage`、`WindowErrorName`、`Runtime::WindowOpen`/`ReadOpenOptions`/`Opened` 全部删除。主脚本的 `web0:window` 不再有第二套约 700 行实现；`web0:app` 只保留宿主函数，`MakeBuiltinExport` 的字符串分派缩成一张值表。

## 二、核心设计与规范要求

1. `Runtime` 在 `Start()` 就创建唯一的 `PluginContext`（`CallerKind::kHost`，origin `app://localhost`，runner 是宿主线程），不再等到第一个插件模块。`plugin_context()` 永远非空；`AppLoadPlugin` 里“有 context 就说明模块已绑定”的旧判断改成 `PluginContext::has_bound_module()` 的显式标志。
2. `web0:window` 的合成模块从 `Runtime::MakeBuiltinExport` 断开：`ModuleLoader::LoadBuiltin` 调 `plugin_context()->BindBuiltin(*builtin, AllCap())` 得到对象，`EvaluateBuiltin` 按导出名从对象取值填 `SetSyntheticModuleExport`；`BuiltinCall` 已经是这些值的入口。`web0:app` 的宿主函数（`name`/`loadPlugin`/`allow`/`keepAlive`/`exit`/`on`/`off` 与常量）仍由 `Runtime` 提供，但 `MakeBuiltinExport` 只处理 `app`，且改为 `AppExportOf(name)` 一张表/一个 `switch`，删除 `module == "window"` 的整段。
3. `PluginContext::BindBuiltin` 缓存裁剪结果：新增 `std::map<BuiltinModuleId, std::vector<const BuiltinExport*>> export_li_`（或按 module+platform 的键），同一 context+module 只调一次 `CropBuiltin`；`ModuleLoader` 与 `BuiltinSource` 从 `PluginContext::ExportsOf(module)` 取同一份。这样 `BindBuiltin`、`LoadBuiltin`、`EvaluateBuiltin`、`BuiltinSource` 四个调用点不再各算一次。`BuiltinSource` 仍只做文本拼接。
4. `BuiltinCall` 补齐主脚本专用窗口导出：`send(win, channel, value)` 与 `onHostMsg(channels, cb)` 从 `Runtime` 移入 `PluginContext`，复用已有的 `HostService::SendToPage`、`msg_sub_li_`、`DeliverBuiltinMsg`。`DeliverBuiltinMsg` 按 `kind_` 分两种参数：页面是 `(channel, data)`，主脚本是 `(windowHandle, data)`；`HostService` 的 `HostContext::msg_deliver` 对宿主 context 也指向 `PluginContext::DeliverBuiltinMsg`，删除 `DeliverHostMessage`。
5. `PluginContext` 成为主脚本窗口调用/事件/消息的唯一状态：`BuiltinCallEntry` 取代 `HostWindowCall`，`BuiltinEvent` 取代 `HostWindowEvent`，`BuiltinMsg` 取代 `MsgSub`，`builtin_call_li_` 取代 `call_li`，`builtin_event_li_` 取代 `HostWindowLi` 的事件订阅。`Runtime` 不再保存每个窗口的 call/msg/event 表；`Runtime::AfterTask` 通过 `Runtime::Get()`（`Start` 设、`Stop` 清，进程唯一）取错误上报入口，删除 `HostRuntimeOf` 的遍历。
6. `self()` 从异步改同步：`PluginContext` 用 `GrantWindowOfToken(token_hi_, token_lo_)` 拿到本 frame 的窗口 id，直接返回 opaque handle，不再走 `HostService::StartOp` 的 UI 往返。`open` 仍返回 Promise；其它窗口调用仍按 UI 完成槽结算。`BuiltinCall` 的参数序统一为“handle 第一，`open` 例外”：`close(win)`、`on(win, kinds, cb)`、`off(win, id)`、`title(win[, text])`、`set(win, obj)`、`boundsSet(win, rect)`、`move(win, x, y)`、`shapeSet(win, obj)`；页面要操作自己的窗口显式传 `self()`，不再有“最后一个参数可选窗口”的隐式规则。
7. `BuiltinWindowIdOf` 只认 opaque handle：去掉裸数字、`{id}` 对象与缺省 0 的旧分支；`BuiltinWindowIdArg` 在参数缺失时返回 0，由调用点拒绝。`open` 的 `parent` 也走 opaque handle。
8. 模块合成只留一个模板：`ModuleLoader` 的 `LoadBuiltin`/`EvaluateBuiltin` 与 `LoadPluginModule`/`EvaluatePlugin` 合并成 `SyntheticModuleOf(key, export_name_li, &EvaluateSynthetic)`，evaluate 里按 `BuiltinModuleId` 或 `Plugin*` 取值的分支集中一处；`IsExportName` 与 `IsFunctionExport` 合并为 `IsExportIdentifier`（放 `builtin.h` 或 `v8_util.h`），删 `plugin_host.cc` 的包装。
9. 删除清单：`Runtime::HostWindowOpCallback`、`WindowOpen`、`ReadOpenOptions`、`Opened`、`open_li_`、`next_open_`；`HostWindow`、`HostWindowCall`、`HostWindowEvent`、`MsgSub`、`HostWindowLi`、`HostRuntimeOf`、`WakeHostWindow`、`DrainHostWindow`、`DeliverHostWindowEvent`、`DropHostWindowEvent`、`DeliverHostMessage`、`HostAppEventMarker` 以外的宿主窗口辅助；`WindowErrorName`；`MakeBuiltinExport` 的 window 分支；`plugin_context.cc` 里旧的 `resolver_li_` 与 builtin call 的重复（保留插件 future 用的那一个）。`host_service.h` 不再需要 `HostWindowState` 之外的 runtime 钩子。

## 三、测试

- `web0_plugin_host_test`：主脚本 kind 的 `BindBuiltin` 导出与页面逐名一致；`self()` 同步返回 handle；`send`/`onHostMsg` 主脚本用例；页面 `onMsg` 与主脚本 `onHostMsg` 的 id 互不串；`CropBuiltin` 计数（测试注入计数）每个 context+module 只加一次。
- `web0_host_test`：真实 runtime 导入 `web0:window` 后 `open`/`bounds`/`title`/`on` 与页面结果一致；主脚本 `open` 的 Promise 由 `BuiltinCallEntry` 结算；`web0:app` 的 `name`/`loadPlugin`/`allow` 仍工作；`self` 不产生 UI task（测试 UI 的 `NumPendingTasks` 不增）。
- 结构：`rg -n "HostWindow|HostRuntimeOf|HostWindowOpCallback|MakeBuiltinExport.*window" embed` 为空；`nm` 不再有 `HostWindowLi` 符号（可在测试脚本里断言）。
- 命令：`bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_host_test`、`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

## 四、相对参考路径

- `./embed/client/host/runtime.cc`
- `./embed/client/host/module_loader.cc`
- `./embed/plugin/plugin_context.cc`
- `./engine/src/v8/include/v8-script.h`
- `./engine/src/gin/public/gin_embedders.h`

## 五、验收标准与执行命令

- 主脚本 `web0:window` 由 `PluginContext::BindBuiltin` 产出，`HostWindow` 双实现与进程级 `HostWindowLi`/`HostRuntimeOf` 删除；`open`/`self`/事件/消息都走 `PluginContext`。
- `CropBuiltin` 每个 context+module 只算一次；`IsExportName`/`IsFunctionExport` 合并。
- `self()` 同步；参数序统一为 handle 第一（`open` 例外）；裸数字/{id} 句柄分支删除。
- 命令：`bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_host_test`、`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

### 甄别记录

- 核验成立：`HostWindowOpCallback`（`runtime.cc:378`）与 `BuiltinCall`（`plugin_context.cc:1657`）是两份同名派发；`HostWindow` 状态从 `runtime.cc:131` 到 `:355`，加上 `MakeBuiltinExport`（`:1905`）与 `ModuleLoader` 的合成/求值，合计约 700 行；`HostWindowLi`/`HostRuntimeOf` 是进程级 `map`/遍历，`HostWindowCall`、`MsgSub`、`DeliverHostWindowEvent`、`DeliverHostMessage`、`DrainHostWindow` 都确认存在。
- 核验成立：`CropBuiltin` 四个调用点分别在 `plugin_context.cc:1273`、`module_loader.cc:184`、`:218`、`builtin.cc:288`（`BuiltinSource`）；不是每模块四次，缓存按 context+module 一次即可。
- 核验成立：`Runtime` 已有 `plugin_context()`（`runtime.cc:2007`）且以 `CallerKind::kHost` 创建，但只在第一个插件模块时创建；本卡把它提前到 `Start()`，并补 `has_bound_module()`，避免 `AppLoadPlugin` 把“有 context”误当“已绑定”。
- 改写：审计说“删 HostWindowLi/HostRuntimeOf 进程级表”，`HostRuntimeOf` 还被 `AfterTask`、`DeliverHostWindowEvent`、`DeliverHostMessage` 用来找 runtime；本卡用 `Runtime::Get()` 单例指针替代，不留遍历。
- 改写：`self` 的同步化需要 grant 表提供窗口 id；1701/1704 把 grant 表移出 `builtin.cc` 后由 `GrantWindowOfToken` 提供，本卡直接依赖它，不把 `self` 留成 Promise。
- 删改：审计把 `web0:app.load` 与主脚本绑定混在一起；`load` 是移动端半成品（1701 删表项），本卡不实现它。
