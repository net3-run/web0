# web0 交接待办

写给接手的 AI。上一个会话把仓库文件夹改名之后，它绑定的旧启动目录不存在了，shell 起不来，工作停在这里。本文按 2026-12-08 的最后已知状态写，之后的变化以 `git status` 和 `git log` 为准。全部做完可以删掉本文件。

## 0. 接手须知

- 仓库在 `/Users/z/git/ui/web0`，原名 `blink_webview`，不要再用旧路径。AtomGit 项目是 `net3/web0`，远端 `git@atomgit.com:net3/web0.git`，分支 `main`。
- 先读 `AGENTS.md`、`issue/index.md`、`issue/todo/README.md`。架构、已核实的不成立假设、卡片格式都在里面；卡片格式的判定逻辑在 `tool/lib/issueCard.js` 与 `tool/lib/planCheck.js`。
- 已经推上去的提交：`3d73d11 init`、`c22da05` 脚本重构、`798f3d4` 文档。
- 本地有一个没推的提交 `6b964bc rename: blink_webview → web0`。提交之前在旧路径上测试与三个检查器全绿，改文件夹之后没有重跑。
- 工作区干净。`engine/src` 也干净，里面的软链现在是 `engine/src/web0 -> ../../embed`。
- 用户已经明确要求过「提交代码，push」，第 1 项是那次要求的收尾。

除 `AGENTS.md` 之外必须守的规矩，都是踩出来的：

- 文档只跑 `bun x mdt`，仓库根和每个 crate 目录各跑一次，生成 `README.md`。不跑 `i18n-site`。
- 不在仓库根跑 `bun fmt`，它会把 `engine/src` 也格式化。提交钩子会跑 `bun fmt --staged --write`，手动格式化也用这一条。
- ninja 构建在跑的时候不改 `engine/src`。
- 构建只用 `engine/src/third_party/ninja/ninja`。`third_party/depot_tools/ninja` 是包装脚本，会回退到 PATH 上的版本，两版的 `.ninja_log` 格式不同，混用会触发全量重编。
- 测试只走 `./test.sh`。`bun test` 带目录参数是子串匹配，会把 `engine/` 里 Chromium 自带的测试扫进来。
- 定位代码先 `./search.sh "<符号>"`，它不索引 `engine/src`，那里直接 grep。
- 代码注释英文，回复中文。只有用户要求时才提交和推送。

## 1. 待办清单

按优先级排。

### 1. 已完成（2026-12-08）

- 改名提交 `6b964bc` 已推送至 `origin/main`。
- 改名漏网字样（`issue/index.md` 与 `0203_native_window_load.md`）已清理。
- P03 插件体系（0301–0309）已按「纯 JS ESM 按需导入、不透明 GC 句柄 + `v8::Private` 防环、`ExternalMemoryAccounter`、自动 V8 Fast API、JSDoc 存根、`--watch` 热重建」深度修订完成。
- 新工期 P13（`issue/todo/13_window_tray_host/`，1301–1306）已完成建卡并与 `issue/index.md`、`issue/todo/README.md` 同步。
- 新工期 P14（`issue/todo/14_app_scaffold_cli/`，1401–1407）已完成建卡：基于 `clap_args` 与 `serde_nt`（`web0.nt`）的 5 端 × x86/arm 脚手架 CLI、SVG 裁剪与 5 端图标/产品图生成、`dylib`/`static`/`rebuild` 三模式与 Docker + `cargo-zigbuild` 交叉编译模板，并已同步 `issue/index.md`、`issue/todo/README.md`、`0309` 与 `1203`。

### 2. 低优先待办：体积测量与小清理

目的是给 0201 的基线 `issue/baseline_mac.md` 留数字。

- Chrome 参照已经量完，还没写进文档。本机安装的 Chrome 158：占盘 1499 MB，703 个文件，框架 512 MB，运行时合计 191.4 MB，zip 716 MB，`tar --zstd -19` 559 MB。量法是一个临时脚本 `/tmp/blink_measure.sh`，重启后可能没了，「运行时合计」的口径以那个脚本为准，脚本丢了就重新定口径并写进基线文档。
- `content_shell` 的测量构建改名时停掉了，停在 27229/41394，当时估算还要 4 小时。
- 参数改名之后构建键变了，旧构建目录作废，可以删，删之前跟用户说一声：`engine/out/161.0.8207.0-aarch64-apple-darwin-static-4403b9e301a3`（4.9 GB）和 `…-795756fbd946`（1.8 GB）。
- 重做的步骤：`bun script/gnGen.js --features preset-minimal` 生成新的 `args.gn`；临时手改 `engine/src/net/BUILD.gn`，把 `enable_websockets` 块里 `server/` 下的 13 个源文件挪到块外，否则 `//content` 无条件编入的 DevTools HTTP 处理器找不到 `net::HttpServer`，链接失败；然后 `(unset GOROOT GOTOOLCHAIN; engine/src/third_party/ninja/ninja -C engine/out/<build_key> content/shell:content_shell)`；量完 `git -C engine/src checkout -- net/BUILD.gn`。只改这一处够不够没有验证到底，早先的链接错误里还有 wasm 的 `script_streamer.cc` 引用，详情见 `issue/index.md` 第八节第 15、19 条。
- 真正要量的是 0201 做出来的客户端 `web0`，这次 `content_shell` 的数字只是提前探路，也可以直接等 0201。

### 6. 小清理，低优先

- `./test.sh` 里 nextest 报 `crate/web0_plugin_derive/Cargo.toml` 声明的 `web0-plugin` 依赖没用到。等 0303 的宏生成代码用到它就消失，届时再决定留不留。
- 审查子代理留了三条结构建议，没做：`script/lib/syncRun.js` 把计划展示、执行、软链维护揉在一起；`patch/lib/patchPlan.js` 的 `patchPlan` 兼了判态、记录、结算三个职责；`tool/lib/featureCheck.js` 跨目录依赖 `script/lib/gnArg.js` 的 `GNI_LI`。
- 本地的 `refs/backup/main-before-reset` 是重置历史前的备份，用户可以删。
- 三个 crate 的 `README.md` 还是 0106 的骨架。根 README 在 `script/build.js` 做出来之前没有「构建客户端」一节。

## 2. 新规划的调研笔记

用户的原话：「怎么比较方便的用 js 创建窗口（多线程模式的窗口渲染），怎么设置窗口的模式（需要区分哪些平台有多窗口），怎么设置系统托盘（可以作为演示的动态库，不需要内置），怎么做无边框窗口的拖拽（类似电子宠物）……rust 开发 api 设计（参考 napi rs）」。

状态：只读了几处源码，设计方向是上一个会话的想法，没有讲给用户，也没有定。

### 已经核实的源码事实

行号对应 `engine/src` 的 `161.0.8207.0`。

- `window.open` 和 `target=_blank` 走 `WebContentsDelegate::AddNewContents`，新的 `WebContents` 连同 `blink::mojom::WindowFeatures` 一起交给嵌入方，位置和尺寸在里面：`content/public/browser/web_contents_delegate.h:205`。同一个文件里还有 `IsWebContentsCreationOverridden`（`:410`）、`CreateCustomWebContents`（`:427`）、`WebContentsCreated`（`:441`）、`CloseContents`（`:240`）、`SetContentsBounds`（`:244`）、`ActivateContents`（`:215`）、`GetIsAlwaysOnTopPopup`（`:546`）、`GetWindowShowState`（`:563`）、`GetWindowBoundsInScreen`（`:827`）。
- Additional Windowing Controls：`CanUseWindowingControls`（`:551`）、`MinimizeFromWebAPI`、`MaximizeFromWebAPI`、`RestoreFromWebAPI`、`SetResizableFromWebAPI`（`:555` 起），Android 与 iOS 上没有这一组。
- 无边框拖拽有现成机制：页面写 CSS 的 `-webkit-app-region`，Blink 算出可拖拽区域，嵌入方在 `WebContentsDelegate::DraggableRegionsChanged` 收到，转交给原生窗口：`web_contents_delegate.h:903`。
- 窗口的形态开关在 `views::Widget::InitParams`：`TYPE_WINDOW` 是带装饰的窗口，`TYPE_WINDOW_FRAMELESS` 是无装饰的窗口（`ui/views/widget/widget.h:240`）；透明度 `WindowOpacity::kTranslucent`（`:254`），注释写明可缩放的窗口在 Windows 上不能透明（`:365`）；`accept_events`（`:373`）；`z_order` 不取 `kNormal` 就是置顶（`:382`）。`force_show_in_taskbar` 字段已经被删（`:234` 的注释），不进任务栏要另找办法。
- 0202 第 4 条与 0203 第 8 条已经定了多窗口的底子：每个窗口一个 `WebContents`，全部窗口共享同一个 `BrowserContext` 和单个 host，`RenderProcessHost::GetCount()` 始终是 1。

由上一条推出来、要用测试确认的结论：所有窗口的页面跑在同一条 `Chrome_InProcRendererThread` 上，一个窗口里的死循环会卡住其它窗口的脚本和布局。确认之后写进 `issue/index.md` 第八节。

### 这些路径不存在，不要引用

上一个会话按印象找过，都不存在：`content/public/browser/web_contents_view.h`、`ui/views/win/desktop_window_tree_host_win.h`、`ui/platform_window/win/desktop_window_tree_host_win.h`、`ui/platform_window/x11/desktop_window_tree_host_x11.h`。Windows 与 X11 的桌面窗口宿主在别处，用 `./search.sh` 或 grep 找 `UpdateDraggableRegions`。

### 待核实

- macOS 上内容视图是否认可拖拽区域。`content/app_shim_remote_cocoa/web_contents_view_cocoa.mm` 一共 675 行，330 行之后没有 `mouseDownCanMoveWindow`，前 330 行和 `content/browser/web_contents/web_contents_view_mac.mm` 没看。
- Windows 与 X11 的 `DesktopWindowTreeHost` 怎么消费 `DraggableRegionsChanged` 给的区域。
- 透明页面怎么开：`WebContents` 或 `RenderWidgetHostView` 的背景色带 alpha 之后 Blink 是否就透明；X11 要有合成器。
- 鼠标穿透：macOS 的 `ignoresMouseEvents`、Windows 的 `WS_EX_TRANSPARENT`、X11 的输入区域；Wayland、Android、iOS 大概率没有。
- 不进任务栏或 Dock：Windows 的 `WS_EX_TOOLWINDOW`、X11 的 `_NET_WM_STATE_SKIP_TASKBAR`、macOS 的 activation policy。macOS 那一个是应用级的，不是窗口级的。
- 合成线程的模型：单进程下每个窗口有没有自己的合成线程。
- Blink 侧 `-webkit-app-region` 在哪里变成 `blink::mojom::DraggableRegion`。

### 平台能力表草稿

下面是平台知识，没有在本项目里核实，逐格核实之后才能写进卡片。

| 能力 | macOS | Windows | Linux X11 | Linux Wayland | Android | iOS |
|---|---|---|---|---|---|---|
| 多窗口 | 有 | 有 | 有 | 有，位置不可控 | 一个 Activity 一个窗口 | 多个 `UIWindow`，iPad 多 scene |
| 无边框 | 有 | 有 | 有 | 有 | 有 | 有 |
| 透明背景 | 有 | 可缩放的窗口没有 | 要有合成器 | 待核实 | 有 | 有 |
| 置顶 | 有 | 有 | 有 | 一般没有 | 没有 | 没有 |
| 不进任务栏或 Dock | 有 | 有 | 有 | 待核实 | 不适用 | 不适用 |
| 鼠标穿透 | 有 | 有 | 有 | 没有 | 没有 | 没有 |
| 系统托盘 | 有 | 有 | 有 | 有 | 没有 | 没有 |

托盘在 `//content` 与 `//ui` 里没有实现，Chrome 自己的在 `//chrome/browser/status_icons`，不在本客户端的链接范围里。所以托盘做成插件，直接调平台接口：macOS 的 `NSStatusItem`，Windows 的 `Shell_NotifyIconW` 加一个隐藏的 `HWND`，Linux 的 StatusNotifierItem，走 D-Bus。

### 设计方向，待用户定

- 客户端内核保留一个窗口管理器：创建、关闭、改样式、改位置都在 UI 线程，`DraggableRegionsChanged` 在这里转交给原生窗口，平台能力表也在这里。
- 窗口管理器通过 C ABI 暴露给插件，是宿主函数表里新增的一组，0301 第 3 条留了这个口子。除了窗口操作，还要有「把闭包投到 UI 线程执行」，托盘在 macOS 上必须回主线程。全部是异步的，JS 线程发起，UI 线程执行，结果经 0306 的唤醒回到 JS 线程。
- JS 接口 `web0.window.*` 由一个随客户端发布的 Rust 插件提供，和第三方插件用同一套 SDK，`window` 是保留名。托盘是可选的演示插件，不内置。电子宠物是端到端的演示：无边框、透明、置顶、不进任务栏、可拖拽、可选穿透。
- 拖拽有两条路，都提供：页面上写 `-webkit-app-region: drag`，按钮上写 `no-drag`；以及程序化的开始拖拽，给自定义行为用。

JS 侧大致长这样：

```js
const pet = await web0.window.create({
  url: 'pet.html', width: 320, height: 320, mode: 'pet',
})
pet.on('move', ({ x, y }) => {})
await pet.setBounds({ x: 100, y: 100 })
await pet.close()
web0.window.capabilities()
```

窗口模式预设：`normal`、`frameless`、`transparent`、`pet`、`tool`、`fullscreen`，每个预设是一组开关的缩写。`capabilities()` 返回当前平台支持哪些，不支持的调用直接拒绝并说明原因，不在各平台悄悄降级。

Rust 侧沿用 0303 的 `#[function]`，宿主服务是带类型的异步方法：

```rust
#[function]
async fn create(env: Env<'_>, opts: WindowOpts) -> Result<WindowId> {
    env.host().window_create(opts.into()).await
}
```

- 工期拆分建议，六张卡：窗口管理器（C++）；宿主函数表里加服务一组，加 Rust 的 `host` 模块；窗口插件；各平台的无边框、透明与可拖拽区域；托盘演示插件；电子宠物演示。前置依赖是 0302、0306、0308，非 macOS 的部分依赖各平台的窗口卡。
- 容易踩的坑：UI 线程与 JS 线程之间的每一次往返都是异步的，窗口事件要并发投回页面所属的线程；上下文销毁后迟到的窗口事件要丢掉；所有窗口共用一条渲染线程，重活放 Rust 侧的 `spawn_blocking` 或 worker，不要同步调用。

## 3. 用户已经定下的

- 项目名 `web0`。上一轮给了 `blink_client`、`blink`、`blinkcore` 三个候选，用户自己另起了这个名字，已经离开 blink 家族。
- 仓内的标识全部跟着改，包括可执行目标、GN 参数、crate 名、C 前缀和 JS 根命名空间，对照表在提交 `6b964bc` 的说明里。
- 托盘做成演示插件，不内置。
