# 1702 WindowOp 单一 DTO 与 open 选项链统一

目标包: embed
目标文件: ./embed/plugin/window_op.h, ./embed/plugin/window_options.h, ./embed/plugin/window_options.cc, ./embed/plugin/host_service.h, ./embed/plugin/host_service.cc, ./embed/plugin/plugin_context.cc, ./embed/client/host/window_open.h, ./embed/client/host/host_services.h, ./embed/client/host/runtime.h, ./embed/client/host/runtime.cc, ./embed/client/browser_main_parts.cc, ./embed/client/host_service_ui.h, ./embed/client/host_service_ui.cc, ./embed/client/window_create.h, ./embed/client/window_create.cc, ./embed/client/window_mgr.h, ./embed/client/app_url.h, ./embed/client/config.cc, ./embed/BUILD.gn
前置依赖: 1701

## 一、闭环目标

`open` 只有一条 ask 链：JS 的选项对象经一个解析器变成 `plugin/window_op.h` 的 `WindowOp`，主脚本、页面、worker、`new_window` 的 answer 都交同一个 `WindowOp`；UI 侧只在一个函数里把 `WindowOp` 变成窗口策略检查的输入。`host::OpenWindowOptions`、`OpenWindowResult`、`OpenWindowCallback`、`OpenWindowFn` 与 `HostServices::open_window` 全部删除，`WindowCreateAsk` 不再作为第二份 ask 存在。URL 拼装与 trust/nav 旧文本兼容分支一并清掉。

## 二、核心设计与规范要求

1. `WindowOp`、`WindowOpKind`、`kEdgeX/Y/Width/Height/All`、`CallerKind`、`HostCaller` 从 `host_service.h` 移到 `embed/plugin/window_op.h`。`window_op.h` 只依赖 `web0_plugin.h` 的 ABI 常量与标准库，不 include `host_service.h`、`client/*`；`host_service.h` 反向 include 它。`WindowAction` 与能力表归 1701 的 `plugin/cap.h`，`window_mgr.h` 不再为了 `WindowAction` 拉进整个 `host_service.h`。
2. `embed/plugin/window_options.h/.cc` 是唯一解析器：`bool ReadWindowOp(v8::Isolate*, v8::Local<Context>, v8::Local<Value> options, WindowOp* seed, WindowOp* out, std::string* error)`。`seed` 带 caller（`HostCaller`、`caller_cap`、`caller_is_host`）与默认值；`open` 要求 `url`，`new_window` 的 answer 可以不带 url 而继承请求的 url。解析规则只认 ABI 数值：`trust`/`nav`/`mode` 是数字，`width`/`height`/`min_*`/`max_*`/`x`/`y`/`background` 是整数，`show`/形状开关是布尔，`title` 是字符串；旧的 `trust: "app"`、`nav: "external"`、裸数字句柄、`{id}` 对象全部删除。`cap_li` 只在主脚本/`new_window` 的 answer 里解析，页面 `open` 的 cap 由 `AppPageCap() & caller_cap` 直接给出。
3. `Runtime::ReadOpenOptions`（`runtime.cc:1642`）、`PluginContext::OpenOptionsOf`（`plugin_context.cc:193`）删除，改调 `ReadWindowOp`；`Runtime::WindowOpen` 在 1703 删除前只负责构造 `WindowOp{kCreate}` 并交给服务，不再碰 `OpenWindowOptions`。`PluginContext::BuiltinCall` 的 `open` 分支同样只构造 `WindowOp`。
4. `WindowCreateAsk` 整体删除。`CreateWindowChecked` 改成 `Window* CreateWindowChecked(WindowManager*, const WindowOp&, std::string* error, web0_pl_status_t* status)`：`op` 自带 `url`、`trust`、`nav`、`cap`、`caller_cap`、`caller_is_host`、`mode`、形状、尺寸、标题、背景、`show`、`parent`。函数内部用 1701 的 `window_shape.h` 生成 `NativeWindowOptions`，用 `app_url.h` 的 `WindowUrlOf` 得到 `GURL`，然后走原来的策略检查。`HostServiceUi::Create` 不再逐字段拷贝（删 `host_service_ui.cc:357-391` 的 35 行映射），直接调用它；`BrowserMainParts::OpenWindowOnUi`（`browser_main_parts.cc:402-464`）删除，`NewWindowAnswerOnUi` 只把 answer 的 `WindowOp` 交给同一个检查。
5. `HostServices` 删除 `open_window` 与 `HostServices::open_window` 的捕获；`host/window_open.h` 整个文件删除；`Runtime::Opened`、`open_li_`、`next_open_` 删除（1703 把 `open` 并入 `BuiltinCall`）。`NewWindowAnswerFn` 改为 `(uint64_t request, bool open, WindowOp ask)`，`AppNewWindowAnswer` 用 `ReadWindowOp` 构造 `WindowOp`。`host::OpenWindowResult` 用 `HostResult`；`host::OpenWindowCallback` 用 `base::OnceCallback<void(HostResult)>` 或直接随 1703 的 Promise 槽消失。
6. `embed/client/app_url.h` 收口 URL：`AppPageUrl(text)`、`SiteUrl(path)`、`WindowUrlOf(text, trust)`。`config.cc` 的 `SiteUrl`、`window_create.cc` 的 `WindowUrlOf` 删除，调用点改 include `app_url.h`；`AppPageUrl` 仍是 app 源的唯一拼装点。
7. 三处 ask 映射合一的具体所指：`Runtime::ReadOpenOptions`（JS→host DTO）、`PluginContext::OpenOptionsOf`（JS→WindowOp）、`BrowserMainParts::OpenWindowOnUi`（host DTO→WindowCreateAsk）三处删除；`HostServiceUi::Create`（WindowOp→WindowCreateAsk）随 `WindowCreateAsk` 删除，`CreateWindowChecked` 成为唯一映射。验收时在 `embed/` 下搜不到 `OpenWindowOptions`、`WindowCreateAsk`、`open_window`。
8. 不保留任何“旧写法还能用”的分支：`trust` 字符串、`nav` 字符串、`cap_li` 以外的旧字段名、`bounds` 的裸对象兼容都不收。参数顺序与 `open` 例外在 1703 统一，本卡只保证选项对象到 `WindowOp` 的字段语义。

## 三、测试

- 解析器单元测试（宿主，无 Blink）：逐个字段写对/写错；`trust/nav/mode` 越界拒绝；`cap_li` 未知名字拒绝；页面 `open` 的 cap 不超过 caller；主脚本 cap 为全部；网页窗口 cap 为空；`url` 缺失/相对路径在网页窗口拒绝；`min/max` 与 `width/height` 的 0 值语义；`new_window` answer 不带 url 时继承 seed。
- 创建链：`web0_plugin_host_test` 的 `Create` 用例改走 `WindowOp`；`web0_host_test` 的 `open`；`web0_client_test` 的 `config`/`window_create` 链接后仍过。
- 结构：`rg -n "OpenWindowOptions|WindowCreateAsk|open_window|OpenWindowResult" embed` 为空（测试卡里允许出现字符串断言，代码里没有）。
- 命令：`bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_host_test`、`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

## 四、相对参考路径

- `./embed/plugin/host_service.h`
- `./embed/client/host/window_open.h`
- `./embed/client/window_create.h`
- `./embed/client/browser_main_parts.cc`
- `./engine/src/ui/base/mojom/window_open_disposition.mojom`
- `./engine/src/third_party/blink/public/mojom/frame/frame.mojom`

## 五、验收标准与执行命令

- `host/window_open.h` 删除；`WindowOp` 在 `plugin/window_op.h`；`ReadWindowOp` 是唯一 JS 选项解析器；`CreateWindowChecked` 是唯一 `WindowOp`→`NativeWindowOptions` 的映射。
- `Runtime::ReadOpenOptions`、`PluginContext::OpenOptionsOf`、`BrowserMainParts::OpenWindowOnUi`、`WindowCreateAsk` 删除；`HostServices` 没有 `open_window`。
- 旧的 trust/nav 字符串、裸数字/{id} 句柄兼容分支删除。
- 命令：`bun script/build.js web0:web0 web0:web0_plugin_host_test web0:web0_host_test`、`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client`。

### 甄别记录

- 核验成立：`host::OpenWindowOptions`（`client/host/window_open.h:24`）确实存在，`Runtime::WindowOpen` 用它、`BrowserMainParts::OpenWindowOnUi` 再逐字段搬到 `WindowCreateAsk`（`browser_main_parts.cc:421-455`）；`WindowCreateAsk`（`client/window_create.h:32`）是第二份 ask；`WindowOp` 目前住在 `host_service.h:181`，把服务头带进 `runtime.h`/`plugin_context`。
- 核验成立：`ReadOpenOptions` 的 `trust` 字符串分支（`runtime.cc:1721-1727`）与 `nav` 字符串分支（同函数后半）是旧文本兼容；`BuiltinWindowIdOf` 还认裸数字与 `{id}` 对象，本卡与 1703 一并删。
- 改写：审计说“三处 ask 映射”，实际有四处：上述三处加 `HostServiceUi::Create` 的 `WindowOp`→`WindowCreateAsk`。前两处是 JS 解析，第三处是 host DTO 搬运，第四处是 UI 检查输入；本卡把前三处删掉、第四处并进 `CreateWindowChecked`，所以最终只有一条链。
- 改写：审计建议保留 `WindowCreateAsk` 作为策略检查输入。它和 `WindowOp` 字段几乎一一对应，只多一个 `NativeWindowOptions`，保留就是第二份 DTO；本卡直接删，检查函数内部生成原生选项。
- 删改：`HostServices::open_window` 与 `OpenWindowCallback` 在 1703 会随 Promise 槽一起消失；本卡先删接口，避免 1703 再改一次 `HostServices`。
