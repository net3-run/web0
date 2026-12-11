# 1602 权限 API 与能力模型

目标包: embed
目标文件: ./embed/client/cap.h, ./embed/client/cap.cc, ./embed/rust/cap/src/lib.rs, ./embed/rust/cap/src/ffi.rs, ./embed/rust/cap/src/error.rs, ./embed/include/web0_cap.h, ./embed/client/security.h, ./embed/client/security.cc, ./embed/client/window_kind.h, ./embed/client/window.h, ./embed/client/window.cc, ./embed/client/window_mgr.h, ./embed/client/window_mgr.cc, ./embed/client/browser_main_parts.h, ./embed/client/browser_main_parts.cc, ./embed/client/browser_client.h, ./embed/client/browser_client.cc, ./embed/client/host/window_open.h, ./embed/client/host/runtime.cc, ./embed/rust/policy/src/lib.rs, ./embed/rust/policy/src/ffi.rs, ./embed/include/web0_policy.h, ./embed/BUILD.gn
前置依赖: 0204, 0302, 1601, 1608

## 一、闭环目标

权限的规则由启动脚本建立：`import { allow } from 'web0:app'`，`allow(origin, name_li)` 一条一条加，第一个窗口之前编译成只读的策略表，之后冻结。窗口服务按调用者身份与窗口被授予的能力放行或拒绝。窗口分应用窗口与网页窗口两类，网页内容进不了有特权的形态。导航、`window.open` 与外链都有明确去向。远程页面与跨源子 frame 拿不到任何窗口与应用能力，应用页面默认只动得了自己的窗口。

本卡做能力表的消费一侧。身份由宿主给：`WindowCaller` 与 `OpenWindowOptions` 带着调用者的窗口、来源与能力集，`open` 的入口把主脚本的身份填成宿主；C ABI 的 `web0_pl_caller_t` 与 SDK 从上下文填写是 1302，页面侧的 `web0:window` 是 1603。判定本身不依赖产出侧，窗口管理器与导航策略先按这张表工作。

## 二、核心设计与规范要求

1. 身份由宿主给，不由 JS 传。`WindowCaller` 记着调用者是主脚本、页面的 `window_id` 与来源，还是 worker；`OpenWindowOptions` 的 `caller_cap` 与 `caller_is_host` 由宿主填，JS 的参数里没有这两项的位置。窗口服务只信身份，请求里的 `window_id` 是操作目标，不是身份。调用者必须是窗口里此刻的文档：提交来源与调用者的来源相同且可信，换过来源的旧文档不再代表这个窗口（1302 接上后由它填）。
2. 能力是一张封闭的小词表，判定在树内 crate `web0_cap`（Rust）：名字查不到即拒绝，C++ 的 `cap.cc` 只是薄壳。名字写错在 `open` 时拒绝，不悄悄放过：
   - `win:read`：读自己窗口的边界、状态、标题、缩放比与平台能力表；
   - `win:write`：改自己窗口的边界、标题与显隐，移动（含平台原生的 `drag`）、最小化、最大化、还原、聚焦、关闭自己；
   - `win:shape`：改自己窗口的形态，即无边框、透明、置顶、鼠标穿透（`accept_events`）与转发（`forward_mouse`）、不进任务栏；
   - `win:create`：创建窗口；
   - `win:others`：按句柄操作别的窗口，读、写、形态都按对方被授予的范围；
   - `msg:host`：与主脚本互发消息；
   - `app:lifecycle`：保活与结束进程。生命周期事件只发给主脚本，不因为这项能力发给页面。

   一次调用里同时有 `win:write` 与 `win:shape` 的字段时（`set` 与 `open`），逐字段判定，缺任何一个字段所需的能力就整次拒绝，不部分执行。移动端的窗口能力表为空，`web0:window` 不可导入，`win:*` 的名字仍留在词表里，只是没有平台授予它们。
3. 默认拒绝。主脚本拥有全部能力。应用页面默认得到 `win:read` 与 `win:write`，所以移动、最小化、改标题不用配置就能用；`win:shape`、`win:create`、`win:others`、`msg:host` 与 `app:lifecycle` 必须显式授予。创建窗口时 `cap_li` 写的是完整集合，不写就是默认集，写成空列表就是什么都不给。
4. 授权不能升权。调用者开新窗口，必须持有 `win:create`，给新窗口的能力必须是它自己能力的子集；超出的在 `OpenWindowOnUi` 里拒绝，窗口不建。网页窗口的授权恒为空，调用者写了什么都不算。`win:create` 只管创建：创建出来的窗口对创建者来说是别的窗口，操作它需要 `win:others`。
5. 权限策略由启动脚本声明，判定在 Rust 的 `web0_policy`（0206），中间只隔着 `embed/client/security.*` 与 `policy.*` 一层薄壳：
   - `allow(origin, name_li)` 只能在主脚本里调，只能在第一个窗口之前调。名字写错、来源模式写错，抛 `Error`。第一次建窗时冻结；之后再调抛 `name` 为 `StateError` 的 `Error`。
   - 没有 `allow` 调用时只有一条隐式规则：`app://localhost` 允许 `plugin:*`。`allow` 在它之上追加。
   - 有规则的来源是可信来源，可以进应用窗口；只给来源窗口、不给权限的写法是 `allow(origin, [])`。`app://localhost` 永远可信。
   - 规则表在内存里只有一份，编译后的 `web0_policy_t` 对所有线程只读；每次判定取一份快照。策略引擎同时回答“这个来源有没有规则”，即它是不是可信来源。
6. 窗口分两类。应用窗口只加载可信来源。应用窗口可以有特权形态，但只有 `app://localhost` 可以：`allow('*', ...)` 让一个来源可信，是给它权限，不是让它进入透明或置顶的窗口。网页窗口加载任意网址，强制带装饰、不透明、不置顶、不穿透、进任务栏，页面能力恒为空。请求网页窗口时带上这些形态之一，或者让应用窗口加载可信来源之外的地址，都在创建时拒绝。理由只有一条：远程内容不能出现在透明或置顶的窗口里，否则就是现成的点击劫持与覆盖层。
7. 导航去向。应用窗口的顶层导航要离开可信来源时，默认取消并交给系统浏览器（`http`、`https`、`mailto`、`tel`），另两个取值是只取消（`deny`）与明知风险仍然放行（`allow`）。判定放在一个 `NavigationThrottle` 里，在请求开始前完成：
   - `WillStartRequest` 与 `WillRedirectRequest` 共用一次判定；一次导航只交给系统一次。
   - 同文档导航放行；客户端自己的错误页按 URL 放行，别的 `data:` 不放行。
   - 找不到所属窗口时取消，不放行：窗口在首次加载前就进了表，这条只会在关停时遇到。
8. `window.open` 与 `target=_blank` 统一在 `WebContentsDelegate::IsWebContentsCreationOverridden`（`./engine/src/content/public/browser/web_contents_delegate.h:410`）里接管，恒返回真：页面拿不到新窗口，得到 `null`。`http(s)` 的外链交给系统浏览器，其余拒绝。启动脚本用 `on("new_window", cb)` 接管是 1604。
9. 外部协议（`mailto:` 一类）走 `ContentBrowserClient::HandleExternalProtocol`（`./engine/src/content/public/browser/content_browser_client.h:2494`）与 `OpenURL`（`./engine/src/content/public/browser/content_browser_client.h:1609`），按窗口类别、发起来源与去向表处理，不静默弹系统对话框。只有应用窗口里、由 `app://localhost` 的顶层文档发起、且带用户手势的协议才交给系统。测试模式下系统浏览器换成一行可观测的日志。
10. 边界写进文档，不夸大。这套模型拦的是网页来源的 JS 误用或恶意使用窗口与应用能力。单进程没有沙箱，渲染器被攻破就是整个进程被攻破，这一点和任何单进程浏览器相同。插件是完全信任的原生代码。`--remote-debugging-port` 是完全特权通道，只在 `devtools` 构建里认，并且只绑回环（0606）。
11. 拒绝的形态统一。`WindowManager::Allow` 拒绝时打一行日志，写明来源、窗口、动作与缺的能力；窗口管理器不碰原生窗口。JS 侧的 `NotAllowed` 由 1302/1303 把这次拒绝转成 `Error`；规则在冻结之后再加是 `StateError`，已经在 1608 落地。

## 三、测试

- `cargo test -p web0_cap`：名字与位的一一对应、未知名拒绝、默认集/显式集合/空集合、子集与缺项、未知位被 `from_bits` 丢掉、C 接口的查名、反查与子集。`cargo test -p web0_policy`：可信来源、不透明来源不匹配 `*`、规则表与 C 接口，`rule_count` 非零却没有列表时报错。
- 端到端（macOS 客户端 `--test`，启动脚本 + 本地页面；系统浏览器换成测试日志）：
  - `allow('app://localhost', ['geolocation'])` 之后页面 `navigator.permissions.query` 得到 `granted`，不写时 `denied`；`allow('*', ['camera'])` 之后远程页面（本地 http 源）得到 `granted`；建窗后再 `allow` 抛 `StateError`。
  - 应用窗口加载白名单外的来源、网页窗口要透明、`cap_li` 里的名字写错、`nav`/`trust` 取值写错：`open` 都拒绝并说明原因。
  - 应用窗口离开可信来源：默认取消并走到系统浏览器（日志），`deny` 只取消；页面还在，仍能写日志；`mailto:` 走同一条去向表。
  - `window.open` 得到 `null`，`http(s)` 外链到系统浏览器。
  - 可信来源的连接失败时显示客户端的错误页，错误页的 `data:` 不被导航策略取消。
- 经 `web0_plugin_example` 与 1302 的窗口原语发起的页面侧用例（`NotAllowed`、一次调用里 `win:write` 与 `win:shape` 缺一即整次拒绝、远程页导入被拒）并入 1302/1303 的验收：本卡已给出被调用的 `Allow` 与能力表。

## 四、相对参考路径

- `./engine/src/content/public/browser/web_contents_delegate.h:240`
- `./engine/src/content/public/browser/web_contents_delegate.h:410`
- `./engine/src/content/public/browser/web_contents_delegate.h:478`
- `./engine/src/content/public/browser/content_browser_client.h:1298`
- `./engine/src/content/public/browser/content_browser_client.h:1609`
- `./engine/src/content/public/browser/content_browser_client.h:1621`
- `./engine/src/content/public/browser/content_browser_client.h:2494`
- `./engine/src/content/public/browser/navigation_throttle.h:56`

## 五、验收标准与执行命令

- `bun script/build.js web0:web0` 通过；`cargo test -p web0_cap`、`cargo test -p web0_policy`、`./test.sh`、`./sh/clippy.sh`、`gn check //web0:web0_client` 全绿；上述端到端用例全过。
