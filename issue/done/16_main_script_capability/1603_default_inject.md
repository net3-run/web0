# 1603 内置模块：web0:window 与 web0:app 的 ESM 导入

目标包: embed
目标文件: ./embed/plugin/builtin.h, ./embed/plugin/builtin.cc, ./embed/plugin/plugin_host.h, ./embed/plugin/plugin_host.cc, ./embed/plugin/plugin_loader.cc, ./embed/plugin/plugin_context.h, ./embed/plugin/plugin_context.cc, ./embed/plugin/plugin_frame_observer.cc, ./embed/plugin/host_service.h, ./embed/plugin/host_service.cc, ./embed/client/browser_client.cc, ./embed/client/renderer_client.cc, ./embed/client/window.h, ./embed/client/window.cc, ./embed/client/window_mgr.h, ./embed/client/window_mgr.cc, ./embed/client/host/module_loader.cc, ./embed/client/host/runtime.cc, ./embed/client/config.h, ./embed/client/config.cc, ./embed/BUILD.gn, ./embed/plugin/plugin_host_test.cc, ./embed/plugin/example/reserved.c
前置依赖: 0302, 0306, 1601, 1602, 1606, 1607, 1302

## 一、闭环目标

`window` 与 `app` 是随客户端发布的保留内置模块。启动脚本与受信任页面的主 world 都写 `import { open, self } from 'web0:window'`、`import { arg_li } from 'web0:app'`；没有全局 `web0`，导出按窗口被授予的能力裁剪。worker 拿不到窗口句柄，只拿到模块级函数；跨源子 frame、fenced frame 与网页窗口拿不到任何内置模块。

## 二、核心设计与规范要求

1. 内置表在 C++（`embed/plugin/builtin.h/.cc`）：每个模块有名字、平台可用性、以及每个导出的名字、所需能力与可见上下文（主脚本/页面/worker）。`window` 只在桌面提供；`app` 全平台。`PluginHost::Load` 把 `window`/`app` 当保留名，声明同名插件时拒绝库、保留内置模块，只记日志。`web0:window` 是内置模块名，不是插件。
2. 页面与 worker 的导入走现有 `web0:` 加载链：`PluginLoader` 先查内置表，再查插件；生成 `const __web0_m = __web0Bind("<名字>"); export const <导出> = __web0_m.<导出>;`。模块请求不携带窗口身份，同一来源可能有多个窗口，且页面可能在 UI 线程发布授权之前就发起请求，所以浏览器侧写入该上下文种类（页面/worker）与平台的全部导出名；真正的裁剪在渲染线程：`PluginContext::Bind` 用本 frame token 的授权快照裁剪对象。`__web0Bind` 是页面可调用的全局，只裁源码会被绕过。`PluginContext::Install` 在「有内置模块可用」或「有插件可导入」时装 `__web0Bind`，不再要求至少一个插件。
3. 主脚本的合成模块与页面共用一张表：`ModuleLoader` 按完整名字精确分派 `web0:window`/`web0:app`，不再用子串；缓存键统一为 `web0:<名字>`，`web0://<名字>/` 与 `web0:<名字>` 是同一个模块。移动端没有 `window`。主脚本的 `web0:app` 在 1606 的 `name`/`loadPlugin`/`allow`/`arg_li` 之上加只读常量；页面与 worker 只有常量。
4. 能力来源：UI 线程在主 frame 提交前（`ReadyToCommitNavigation`），把该窗口的授权位图与即将提交的来源按 frame token 发布到进程级只读快照（单进程布局），早于页面脚本。`PluginContext` 只存 token，在 `Install`/`Bind` 时读快照；快照缺失或过期时按「无能力」处理，fail closed。worker 按来源解析唯一窗口的授权；零个或多个同源窗口时不给内置模块。页面拿到的 `Bind` 对象由这份授权裁剪，JS 参数里没有能力也没有窗口 id。
5. 页面 `web0:window` 本卡导出 1302 已经具备的原语：`open`（`win:create`）、`close`/`show`/`hide`/`move`/`drag`（`win:write`）、`bounds`/`boundsSet`（`win:read`/`win:write`）、`ignoreMouse`/`shapeSet`（`win:shape`）、`on`/`off`（`win:read`）与页面 `self`（`win:read`，worker 没有）。每个窗口调用返回 Promise：C++ 内置模块建 `Promise::Resolver`，把 1302 的完成槽 token 与当前上下文 waker 记下，UI 完成或 wake 后用 `call_take` 结算；拒绝转成 `name` 为 `NotAllowed`/`NoWindow`/`Unsupported` 的 `Error`，消息带窗口与原因。`title`、`minimize`、`maximize`、`restore`、`focus`、`set`、`ready` 与更多事件种类是 1303，本卡不导出。
6. 页面与 worker 的 `web0:app` 只导出只读常量 `arg_li`（冻结数组）、`app_dir`、`exe_dir`、`name`、`version`。`allow`、`loadPlugin`、`load`、`keepAlive`、`exit`、`on`/`off` 不导出给页面：`allow`/`loadPlugin` 只在主脚本（1606），`load` 与生命周期是 1604。主脚本的 `name` 仍是 1606 的 setter，页面读到的是当前客户端名的快照。
7. 边界：没有全局 `web0`，也不挂到 `globalThis`/`window`；`typeof web0 === "undefined"`，`typeof window.web0 === "undefined"`。ESM 命名空间与 `Bind` 对象都是只读。跨源子 frame、fenced frame、隔离 world 不建 `PluginContext`，没有 `__web0Bind`，导入失败；浏览器侧内置模块工厂只服务主 frame 的受信任来源（`IsTrustedOrigin` + 顶层 frame），同源子 frame 通过顶层 frame 的上下文与授权。网页窗口的授权为空，`web0:window` 的导出全部被裁掉。
8. 内置模块不走插件策略的 `plugin:<名字>` 判定；可信来源判定与页面的 `allow` 规则分开。插件模块仍按 0302 的规则。加载器拒绝非 UTF-8/超长模块名，模块名只认内置表与已加载插件。

## 三、测试

- 宿主测试（无 Blink）：内置表的名字/平台/导出与能力位；保留名拒绝（`loadPlugin(['window'])` 跳过且日志）；源码生成按能力裁剪；`window` 在移动端不可用；名字精确分派（`web0:app` 不匹配 `web0:myapp`）；`Bind` 对同一授权再次裁剪；快照缺失时无导出。
- 页面端到端（macOS `--test`，启动脚本开白名单页面）：
  - `import { self, bounds } from 'web0:window'` 可用，`typeof web0 === "undefined"`，`typeof window.web0 === "undefined"`；`self()` 的窗口就是页面所在窗口；
  - 没有 `win:create` 时 `open` 是 `undefined`；显式授予后 `open` 可用并返回 Promise；
  - 网页窗口里 `web0:window` 导入失败；跨源 iframe 导入失败；同源 iframe 通过顶层窗口的授权工作；
  - worker 里没有 `self`，模块级函数在授权下可用；
  - `import { arg_li, app_dir, version } from 'web0:app'` 可用且只读；页面没有 `allow`/`keepAlive`/`exit`/`on`。
- 主脚本：`import { open } from 'web0:window'` 与 `import { arg_li, name } from 'web0:app'` 仍工作；`web0:example` 的插件导入归 0302/0309，不在本卡。
- `./test.sh`、`./sh/clippy.sh`、`bun script/build.js web0:web0 web0:web0_plugin_host_test` 全绿；真实多进程/多线程与移动端用例归平台卡。

## 四、相对参考路径

- `./engine/src/content/public/renderer/render_frame_observer.h:116`
- `./engine/src/content/public/renderer/content_renderer_client.h:433`
- `./engine/src/v8/include/v8-script.h:371`
- `./engine/src/v8/include/v8-script.h:401`
- `./engine/src/gin/public/gin_embedders.h:18`

## 五、验收标准与执行命令

- 内置表、保留名、页面/worker/主脚本三条加载路径与能力裁剪完成；`web0_plugin_host_test` 与页面端到端用例通过。
- `cargo test -p web0_plugin -p web0_plugin_sys`、`./test.sh`、`./sh/clippy.sh` 通过。
- 未做（明确转卡）：`title`/`minimize`/`maximize`/`restore`/`focus`/`set`/`ready` 与更多事件归 1303；`keepAlive`/`exit`/`on`/`off`/`load` 归 1604；主脚本的插件 ESM 归 0302/0309；worker 公开 token 的 Blink 补丁归后续。

### 实现记录

### 文件

- 新增 `embed/plugin/builtin.h/.cc`：内置表、平台、保留名、按调用者/授权裁剪、ESM 源码生成，以及按 frame token 的授权快照。只有 base，没有 V8/Blink。
- `embed/plugin/plugin_host.h/.cc`：`window`/`app` 是保留名，配置里的同名插件与库自报的同名都跳过并记日志；`IsReservedName` 供测试与加载共用。去掉「只加载一次」的 `loaded_` 闩锁：表只由 `loaded_path_li_` 按路径去重，第二次 `loadPlugin` 仍可追加，活上下文计数继续保护表不移动。
- `embed/plugin/plugin_loader.cc`：`web0:<名字>` 先查内置表，再查插件；两个加载器共用 `BuiltinNameOfUrl` 的同一条规则（`web0:app`、`web0:app/`、`web0://app`、`web0://app/` 同名，路径越过名字就是 404），名字只认精确匹配、校验 UTF-8；内置模块只服务 `IsTrustedOrigin`，源码按 page∪worker 生成；`web0:window` 在 Android/iOS 上不提供，`web0:app` 照常。
- `embed/plugin/plugin_context.h/.cc`：`Install` 在有内置模块或有插件时都装 `__web0Bind`；`Bind` 先查内置名，按 caller kind（主脚本/页面/worker）与 frame token / worker 出生时的授权裁剪；内置模块的导入拒绝抛 `name` 为 `NotAllowed` 的 `Error`。`web0:window` 的导出实现为 1302 调用的 Promise 适配器，`web0:app` 的页面导出是只读常量。事件订阅、off 与关闭清理都在这里。
- `embed/client/host/module_loader.cc/.h`、`runtime.cc/.h`：主脚本用同一张内置表，按 `web0:<名字>` 精确分派，缓存键统一为 `web0:<名字>`；`web0:app` 新增 `app_dir`、`exe_dir`、`version`，保留 1606 的 `name`/`loadPlugin`/`allow`；移动端没有 `window`。
- `embed/client/config.h/.cc`、`browser_client.cc`：`AppDir()`、`ExeDir()`、`ClientVersion()`；UA 的版本串改为 `ClientVersion()`，只有一处。
- `embed/client/window_mgr.h/.cc`、`window.h/.cc`：`ReadyToCommitNavigation` 只发布新 token 的 grant、保留仍在运行的旧文档的 grant；`DidFinishNavigation` 在主 frame 提交后调用 `OnMainFrameCommitted`，用 `ClearGrantsOf`（含 `GrantClearWindow`）退休该窗口的全部旧 token，再发布活 token。窗口销毁时同样清掉该窗口的所有 token，管理器销毁时清空整表。BFCache 恢复没有 ready-to-commit 时，提交回调按当前 main frame 的 token 与已提交来源补发布。
- `embed/BUILD.gn`：`builtin.cc/.h` 加进 `plugin_host`；`:plugin_host` 进 `web0_client` 的 public_deps；测试链接 `:cap` 以核对能力位；新增 `web0_plugin_reserved` 测试库。
- `embed/plugin/plugin_host_test.cc`：13 个内置表/保留名/裁剪/源码/精确名/移动端/快照/URL/能力位用例，含同名 dylib 被跳过与第二次 `Load` 可追加。
- `README.md`、`i18n/zh/README.md`：新增「页面里的内置模块」一节，说明页面与 worker 的导出、授权裁剪、Promise 与 1303/1604 的边界。

### 设计与取舍

- 内置表：`window` 的导出与能力位为 `open`/`win:create`，`close`/`show`/`hide`/`move`/`drag`/`boundsSet`/`win:write`，`bounds`/`on`/`off`/`self`/`win:read`，`ignoreMouse`/`shapeSet`/`win:shape`；`self` 只给页面。`app` 的 `arg_li`/`app_dir`/`exe_dir`/`name`/`version` 给三种上下文，`loadPlugin`/`allow` 只给主脚本。`window` 只在桌面，`app` 全平台。
- 授权快照：UI 线程在 `ReadyToCommitNavigation` 发布新 token 的 `{window_id, cap, origin}`，旧文档的 token 与 grant 保留到提交，避免导航中的旧页面突然 `NoWindow`；提交后 `OnMainFrameCommitted` 退休该窗口的全部旧 token 并重新发布活 token。`GrantOfOrigin` 在来源下有多窗口、或同一窗口的条目授权不一致时都返回「无能力」，不拿陈旧 token 猜。页面上下文按 frame token 现读；worker 在构造时解析一次并冻结，之后同源窗口关闭也不会让它拿到另一个窗口的授权。页面缺条目按 0，worker 零个或多个同源窗口都给 0；JS 参数里没有能力也没有窗口 id。
- 子 frame：`PluginFrameObserver` 要求整个祖先链都与 frame 同源，而不只是与 Top() 同源；跨源祖先里的 app 源子 frame 拿不到 `__web0Bind`。fenced frame 与隔离 world 照旧不建上下文；同源子 frame 用顶层 frame 的 token。
- 源码与 Bind：浏览器侧写 page∪worker 的全部导出名。原因是模块请求不带 frame token，同一来源的多窗口与「页面脚本早于 UI 提交通知」都会让来源/帧推断不可靠；写全名后 `Bind` 是唯一裁剪点，未授权的值是 `undefined`。`web0:window` 的裁剪结果为空时 `Bind` 抛 `name` 为 `NotAllowed` 的 `Error`，所以网页窗口的导入失败，而不是拿到一个空对象。源码要么整块生成，要么因导出名不是标识符返回空（404），不留半个模块。纯函数 `CropBuiltin`/`BuiltinSource` 仍按授权裁剪，宿主测试覆盖。
- Promise 适配器：每个窗口函数建 `Promise::Resolver`，把 `{abi_version, struct_size, waker{ctx=host_id, wake}}` 交给 `HostService::StartOp`；waker 在上下文 runner 上投一次 drain，drain 用 `call_take` 取结果并结算。同一个上下文只投一个 drain，完成落在 drain 期间会在其后补一次。`open`/`self` 与其余写操作 resolve `{id}`，`bounds` resolve `{x,y,width,height}`；`self` 忽略参数，永远是调用者自己的窗口。失败按 `NOT_ALLOWED`/`ARG`/`BORROW` → `NotAllowed`、`NO_WINDOW`/`CLOSED` → `NoWindow`、`UNSUPPORTED`/`ABI` → `Unsupported`、`STATE` → `StateError` 映射，消息不再出现 `Error: Error:` 的双前缀。`open` 的默认/显式 `cap_li` 都与调用者授权取交集。关闭上下文时先置 alive=false、退订 waker、清 resolver，再 `UnregisterContext`。
- 事件：`on(kind_li|mask, cb)` 同步返回订阅 id，`off(id)` 同步取消；回调数据带 `v8::Global<Function>`，在上下文 runner 上 drop 一次；上下文关闭时先清函数再让服务 drop。
- 页面 `web0:app` 的 `name` 是客户端名快照，主脚本的 `name` 仍是 1606 的 setter；`arg_li` 冻结。页面没有 `allow`/`loadPlugin`/`load`/`keepAlive`/`exit`/`on`/`off`。
- 无全局 `web0`：没有向 `globalThis`/`window` 挂任何东西；ESM 命名空间只读，`__web0Bind` 返回的对象 `SetIntegrityLevel(kFrozen)`。

### 测试与结果

- `bun script/build.js web0:web0 web0:web0_plugin_host_test` 通过；`web0_plugin_host_test` 50 个用例全过（新增 13 个：表名/平台/导出、保留名、同名 dylib 跳过与第二次 Load、配置里的保留名、能力位与 `web0_cap` 一致、URL 四种拼写、授权裁剪、全量源码对小授权、精确名、移动端无 window 且无插件、快照缺失与发布/清除、多窗口/授权不一致 fail closed）。
- `./test.sh`：73 个 JS 测试、185 个 Rust 测试全过；`./sh/clippy.sh` 无警告；`gn check //web0:web0_client` 与 `//web0:web0_plugin_host_test` 通过。
- 页面端到端（macOS `--test main.js a b`，实际运行日志）：
  - 主脚本 `import { open } from 'web0:window'`、`import { name, loadPlugin, allow, arg_li, app_dir, exe_dir, version } from 'web0:app'` 可用；`arg_li` 是 `["a","b"]` 且冻结。
  - 默认应用页面：`typeof web0`、`typeof window.web0` 都是 `undefined`；`self()` 得本窗口 `{id}`，`bounds()` 得 `{x,y,width,height}`；`typeof open === "undefined"`，`title`/`minimize`/`keepAlive`/`exit` 都 `undefined`；`web0:app` 只有常量，`loadPlugin`/`allow`/`on`/`off` 都 `undefined`，`arg_li` 冻结。
  - 同源 `app://localhost/child.html` iframe 的 `import('web0:window')` 与 `bounds()` 工作。
  - 跨源（`data:` 不透明来源）iframe 的导入失败，日志有 `the origin null may not import the module window`。
  - 显式 `win:create` 的页面 `open` 是函数，`await open(...)` 得 `{id}` 并开出新窗口；新窗口只有 `win:read`/`win:write`，`open` 是 `undefined`。
  - `trust: 'web'` 的网页窗口导入 `web0:window` 失败，`Error` 名为 `NotAllowed`；`web0:app` 常量仍可读。
  - `on(['moved','resized'], cb)` 返回订阅 id，`off(id)` 不崩。
- 多窗口同源：两个应用窗口同时存在时页面仍能导入并各自裁剪（源码写全名，`Bind` 用各自 frame token），不依赖来源唯一。连续 3 次运行结果一致；窗口 3 由页面 `open` 开出后立即加载，`self` 解析到窗口 3、`bounds` 读回 420×320，`open` 仍按它的 `win:read`/`win:write` 被裁掉。授权在 `ReadyToCommitNavigation` 发布，消除了首屏导入与快照发布的竞争。
- 导航：`page1.html` → `page2.html` → `history.back()`，每一步 `import('web0:window')` 与 `bounds()` 都成功，旧文档在导航期间不被提前清掉授权；本次 BFCache 未命中（`pageshow.persisted === false`），回退是重新加载。

### 审阅修复（P1/P2/P3）

- P1 授权冻结：worker 的 grant 在 `PluginContext` 构造时解析一次并保存，`Bind` 只读它；`GrantOfOrigin` 在同一来源有多个窗口或同一窗口条目授权不一致时返回 `nullopt`，不再拿陈旧 token 回答。
- P1 清理：`WindowManager::Drop` 调用 `ClearGrantsOf`（`GrantClearWindow` + 清 `frame_li_`），提交时同样先退休该窗口全部旧 token 再发布活 token；`ReadyToCommit` 只发布新 token，不提前清旧文档。
- P2 子 frame：`PluginFrameObserver` 沿 `Parent()` 检查整条祖先链同源，跨源祖先中的 app 源子 frame 不再拿到 `__web0Bind`；头注释补上受信来源/fenced/顶层 token 规则。
- P2 错误名：内置导入拒绝改用带 `name` 的 `Error`（`NotAllowed`）；`ERR_ARG`/`ERR_BORROW` 归 `NotAllowed`，`ERR_ABI` 归 `Unsupported`；默认 `Error` 不再拼出 `Error: Error:`。
- P2 能力位：宿主测试链接 `:cap`，用 `web0_cap_of_name` 断言 `kCapWinRead/Write/Shape/Create`，Rust 词表仍是权威。
- P2 `self`：强制 `window_id = 0` 并忽略参数，不再退化成 `bounds(otherId)`。
- P2 加载：删除 `PluginHost::Load` 的 `loaded_` 闩锁，`loaded_path_li_` 仍按路径去重，活上下文计数仍挡住表移动。
- P3：删掉 `BuiltinModule::caller`/`BuiltinExport::module`；源码遇非标识符导出返回空而不生成半个模块；源码用 page∪worker；两个加载器共用 `BuiltinNameOfUrl`；`MakeBuiltinExport` 未知 app 名字抛错；不透明来源发布空 origin，`GrantOfOrigin` 拒绝空来源；`OpenOptionsOf` 的 `cap_li` 与调用者授权取交集；`AppDir()` 注释与实现对齐、去掉重复 include；`OnMainFrameCommitted` 改名为 `OnMainFrameReadyToCommit` 并新增提交回调。

### 未做与风险

- worker 端到端没有跑通：本构建里连不含任何导入的普通 `Worker`/blob worker 都不执行、不报错（`web0_web_worker = true`），与内置模块无关；worker 的授权冻结、解析唯一窗口与「没有 `self`」由表与宿主测试覆盖，真实 worker 用例归后续平台卡。
- 跨源 iframe 用 `data:` 不透明来源验证；`http://127.0.0.1` 的跨源子 frame 在本构建被静默拦截（顶层 web 窗口可以加载同一地址），需要平台卡确认本地网络访问策略。
- 导航端到端只覆盖同源 `page1 → page2 → back`，且本构建没有命中 BFCache（`persisted === false`）；没有真实覆盖跨源 RFH 交换、BFCache 恢复不触发 ready-to-commit 的补发布路径、`ERR_ABORTED`/从未提交的导航留下的 token，也没有对多窗口高并发时序做压力测量。
- 浏览器侧源码写全名是为了规避「模块请求没有 frame token」：未授权名字存在但值为 `undefined`。若后续能把 frame token 带进 `web0:` 请求，可恢复按窗口精确裁剪源码。
- `title`/`minimize`/`maximize`/`restore`/`focus`/`set`/`ready` 与更多事件归 1303；`keepAlive`/`exit`/`on`/`off`（主脚本侧）归 1604；主脚本的插件 ESM 归 0302/0309；worker 公开 token 的 Blink 补丁仍未做。
