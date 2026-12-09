# 1602 调用者身份与能力模型

目标包: embed, web0_plugin_sys, web0_plugin
目标文件: ./embed/client/cap.h, ./embed/client/cap.cc, ./embed/rust/cap/src/lib.rs, ./embed/include/web0_cap.h, ./embed/plugin/host_service.cc, ./embed/client/browser_client.cc, ./embed/client/web_delegate.cc, ./crate/sdk/plugin/src/host.rs, ./embed/include/web0_plugin.h
前置依赖: 1302, 0204, 0302

## 一、闭环目标

每一次进宿主服务的调用都带着宿主记下的调用者身份，窗口服务按身份与窗口被授予的能力放行或拒绝。窗口分应用窗口与网页窗口两类，网页内容进不了有特权的形态。导航、`window.open` 与外链都有明确去向。远程页面与跨源子 frame 拿不到任何窗口与应用能力，应用页面默认只动得了自己的窗口。

## 二、核心设计与规范要求

1. 身份由宿主给，不由 JS 传。`PluginContext` 建立时记下来源（主脚本，或页面的 `window_id` 与 origin，或 worker），1302 的每个宿主服务函数都带一个 `web0_pl_caller_t` 参数，由 SDK 从上下文里填，JS 侧没有办法伪造。本卡做的是这张表的消费一侧：窗口服务与导航策略读到身份之后怎么判。窗口服务只信这个参数；请求里的 `window_id` 是操作目标，不是身份。SDK 侧的只读 `env.caller()`（1302）供插件作者做自己的策略。
2. 能力是一张封闭的小词表，判定在树内 crate `web0_cap` 里（Rust，照总纲第三节第 9 条）：名字按下标进完美散列，查不到即拒绝；C++ 的 `cap.cc` 只是接宿主服务的薄壳。清单里写错名字在加载时报错，不悄悄放过：
   - `win:read`：读自己窗口的边界、状态、标题、缩放比与平台能力表；
   - `win:write`：改自己窗口的边界、标题与显隐，最小化、最大化、还原、聚焦、拖拽、关闭自己；
   - `win:shape`：改自己窗口的形态，即无边框、透明、置顶、鼠标穿透、不进任务栏；
   - `win:create`：创建窗口；
   - `win:others`：按句柄操作别的窗口，读、写、形态都按对方被授予的范围；
   - `msg:host`：与主脚本互发消息；
   - `app:lifecycle`：保活与结束进程。生命周期事件只发给主脚本，不因为这项能力发给页面。

   一次调用里同时有 `win:write` 与 `win:shape` 的字段时（`set` 与 `open`），逐字段判定，缺任何一个字段所需的能力就整次拒绝，不部分执行。
3. 默认拒绝。主脚本拥有全部能力。应用页面默认得到 `win:read` 与 `win:write`，所以拖拽、最小化、改标题不用配置就能用；`win:shape`、`win:create`、`win:others`、`msg:host` 与 `app:lifecycle` 必须显式授予。创建窗口时 `cap_li` 写的是完整集合，不写就是默认集，写成空列表就是什么都不给。
4. 授权不能升权。调用者用 `win:create` 开新窗口时，给新窗口的能力必须是调用者自己能力的子集，超出的在创建时就拒绝。`win:create` 只管创建：创建出来的窗口对创建者来说是别的窗口，操作它需要 `win:others`，所以要开窗并操作，两项都授。
5. 窗口分两类。应用窗口只加载白名单里的来源。白名单就是 0206 策略表里有规则的来源，`origin_li` 已经并进那张表；页面能导入哪个模块，另看那张表有没有授予它 `plugin:<模块名>`。窗口能加载什么与页面能拿到什么注入，用的永远是同一张表，匹配器也是 0206 的那一个。应用窗口可以无边框、透明、置顶、穿透。网页窗口加载任意网址，强制带装饰、不透明、不置顶、不穿透、进任务栏，页面能力恒为空。请求网页窗口时带上这些形态之一，或者让应用窗口加载白名单之外的来源，都在创建时拒绝。理由只有一条：远程内容不能出现在透明或置顶的窗口里，否则就是现成的点击劫持与覆盖层。
6. 导航去向。应用窗口的顶层导航要离开白名单来源时，默认取消并交给系统浏览器，另两个取值是只取消（`deny`）与明知风险仍然放行（`allow`）；JS 侧的常量在 1303，清单里写名字。判定放在一个 `NavigationThrottle` 里，在请求开始前完成（`./engine/src/content/public/browser/content_browser_client.h:1621`，取消见 `./engine/src/content/public/browser/navigation_throttle.h:56`）。子 frame 不在白名单来源的，只是什么都没注入，照常显示。
7. `window.open` 与 `target=_blank` 统一在 `WebContentsDelegate::IsWebContentsCreationOverridden`（`./engine/src/content/public/browser/web_contents_delegate.h:410`）里接管。http(s) 交给系统浏览器，其余默认拒绝。主脚本用 `web0.app.on("new_window", cb)` 接管时，可以返回拒绝，也可以返回一组窗口参数，超时未决按拒绝。打开系统浏览器由客户端按平台实现（`NSWorkspace`、`ShellExecute`、`xdg-open`），`//content` 不提供。
8. 外部协议（`mailto:` 一类）走 `ContentBrowserClient::HandleExternalProtocol`（`./engine/src/content/public/browser/content_browser_client.h:2494`）与 `OpenURL`（`./engine/src/content/public/browser/content_browser_client.h:1609`），按窗口类别与去向表处理，不静默弹系统对话框。这一条在 0204 的委托之上加策略，不改它的提示界面。
9. 边界写进文档，不夸大。这套模型拦的是网页来源的 JS 误用或恶意使用窗口与应用能力。单进程没有沙箱，渲染器被攻破就是整个进程被攻破，这一点和任何单进程浏览器相同。插件是完全信任的原生代码。`--remote-debugging-port` 是完全特权通道，只在 `devtools` 构建里认，并且只绑回环（0606）。
10. 拒绝的形态统一。JS 侧抛 `Error`，`name` 为 `NotAllowed`，消息写清楚缺哪个能力、调用者是谁、目标窗口是哪个；宿主侧同时打一条日志，开发期好发现漏授权。

## 三、测试

- `cargo test -p web0_cap`：词表散列的查找与未知名拒绝；授予表的默认集、显式集合与空集合；子集授权检查；清单里写错能力名在加载时报错。
- 端到端（macOS 客户端 `--test`，用 `web0_plugin_example` 经 1302 的窗口原语发起；要授予能力的用例以清单启动）：应用页面创建窗口、操作别的窗口、切形态，各得到 `NotAllowed`；显式授予后放行；一次窗口调用（经测试插件）里同时带 `win:write` 与 `win:shape` 的字段而调用者缺其中一个，整次拒绝，窗口没有变化；远程页面（`--test` 给一个本地起的、不在白名单里的 http 地址）导入 `web0:example` 被拒绝。
- 应用窗口导航到白名单外的来源：默认取消并走到系统浏览器的打开函数（测试里换成可观测的桩）；`deny` 只取消；`allow` 放行。
- 网页窗口请求透明或置顶被拒绝；网页窗口里页面的能力为空。
- `window.open`：http(s) 外链到系统浏览器，`about:blank` 被拒绝。主脚本接管的两条并入 1604 的验收，本卡没有主脚本。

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

- `engine/src/third_party/ninja/ninja -C engine/out/<build_key> web0:web0` 通过，`cargo test -p web0_cap` 与 `cargo test -p web0_plugin` 全绿，上述端到端用例全过。
