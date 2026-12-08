# web0 交接待办

写给接手的 AI。本文按 2026-12-08 的最后已知状态写，之后的变化以 `git status` 和 `git log` 为准。全部做完可以删掉本文件。

## 0. 接手须知

- 仓库在 `/Users/z/git/ui/web0`，原名 `blink_webview`，不要再用旧路径。AtomGit 项目是 `net3/web0`，远端 `git@atomgit.com:net3/web0.git`，分支 `main`。
- 先读 `AGENTS.md`、`issue/index.md`、`issue/todo/README.md`。架构、已核实的不成立假设、卡片格式都在里面；卡片格式的判定逻辑在 `tool/lib/issueCard.js` 与 `tool/lib/planCheck.js`。
- `main` 与 `origin/main` 都在 `65a7ac1`。之后的工作全在工作区里没有提交，`git status` 有一百多个条目，暂存区里有目录搬家留下的记录。提交由用户来做，建议的顺序在第 1 节第 4 组。
- 卡片的状态目录是 `todo`、`ing`、`done`、`reviewed`：`done` 是做完等人审查，`reviewed` 是审查过的。`issue/todo/README.md` 的计数表由 `bun tool/issuePlanCheck.js` 核对。
- `engine/src` 干净，里面的软链是 `engine/src/web0 -> ../../embed`。

除 `AGENTS.md` 之外必须守的规矩，都是踩出来的：

- 文档只跑 `bun x mdt`，仓库根和每个 crate 目录各跑一次，生成 `README.md`。不跑 `i18n-site`。
- 不在仓库根跑 `bun fmt`，它会把 `engine/src` 也格式化。提交钩子会跑 `bun fmt --staged --write`，手动格式化也用这一条，或者只点名要格式化的文件。
- ninja 构建在跑的时候不改 `engine/src`，也不改 `embed/`。构建只用 `bun script/build.js`。
- 构建只用 `engine/src/third_party/ninja/ninja`。`third_party/depot_tools/ninja` 是包装脚本，会回退到 PATH 上的版本，两版的 `.ninja_log` 格式不同，混用会触发全量重编。
- 测试只走 `./test.sh`。`bun test` 带目录参数是子串匹配，会把 `engine/` 里 Chromium 自带的测试扫进来；自己点名目录时要带 `--path-ignore-patterns='engine/**'`。
- 定位代码先 `./search.sh "<符号>"`，它不索引 `engine/src`，那里直接 grep。
- 代码注释英文，回复中文。只有用户要求时才提交和推送。
- 不要抓全屏截图，用户在用这台机器。要看客户端的窗口，按窗口编号抓：`screencapture -x -l <编号> <文件>`，编号用 CGWindowList 按应用名 `web0` 取。
- 前台应用全屏时，新起的窗口开在桌面上，不在可见的空间里，系统把它当作遮挡，Chromium 就节流到不出帧。自动化验证带上 `--disable-backgrounding-occluded-windows --disable-renderer-backgrounding`。
- 结束客户端用 `osascript -e 'tell application id "org.web0.client" to quit'`，它会报 -128「用户已取消」，这是 0202 有意的结果。界面脚本（System Events）在这台机器上没有辅助功能权限，点关闭按钮只能人工做。
- 用 Write 整个重写脚本文件后要看一眼可执行位，`script/build.js` 这样丢过一次。

## 1. 待办清单

按优先级排。

### 1. 已完成（2026-12-08）

- 改名提交 `6b964bc` 已推送至 `origin/main`。
- 改名漏网字样（`issue/index.md` 与 `0203_native_window_load.md`）已清理。
- P03 插件体系（0301–0309）已按「纯 JS ESM 按需导入、不透明 GC 句柄 + `v8::Private` 防环、`ExternalMemoryAccounter`、自动 V8 Fast API、JSDoc 存根、`--watch` 热重建」深度修订完成。
- 新工期 P13（`issue/todo/13_window_tray_host/`，1301–1306）已完成建卡并与 `issue/index.md`、`issue/todo/README.md` 同步。
- 新工期 P14（`issue/todo/14_app_scaffold_cli/`，1401–1407）已完成建卡：基于 `clap_args` 与 `serde_nt`（`web0.nt`）的 5 端 × x86/arm 脚手架 CLI、SVG 裁剪与 5 端图标/产品图生成、`dylib`/`static`/`rebuild` 三模式与 Docker + `cargo-zigbuild` 交叉编译模板，并已同步 `issue/index.md`、`issue/todo/README.md`、`0309` 与 `1203`。

### 2. 已完成（2026-12-08 下一段）

- 0201 已归档：`web0.app` 产出、启停验证、基线体积、三个检查器与 `gn check`。基线在 `issue/baseline_mac.md`，含 147 MB 可执行文件的按符号归因。
- 0401 的三个零风险参数已进 `PURGE_LI`（HSTS 预载表、编译提示、about_credits），实测裸体积 164.4 → 163.6 MB、`zstd -19` 58.5 → 57.8 MB。
- 参考 Electron（161.0.8206.0）与 QtWebEngine 的构建参数对照完成，结论在 `issue/index.md` 第八节第 26–30 条。要点：`gn gen` 读整棵树（5,031 文件、37,511 目标，`--root-target` 不改变），所以被 chrome/ 断言锁住的开关要靠断言处补丁，不靠窄图；SwiftShader 在产物里存活符号为 0，关它只省构建时间。
- 1402 `web0_cfg` 已归档；1403 `web0_icon` 已归档（两轮审查，集成测试 13 个加单元测试 4 个，`file`、`sips`、`iconutil` 验收 `.icns` 与 `.ico`）。

### 3. 已完成（2026-12-08 第三段）

- `opt-size` 档实测并进 `issue/baseline_mac.md`：可执行文件 146.3 → 127.2 MB，裸体积 163.6 → 144.6 MB，`zstd -19` 55.1 → 49.6 MB。
- 重规划，用户的原话在第 3 节。落地的地方：
  - 目录按「给谁用」分层，0107 已归档：`crate/sdk/`、`crate/tool/`，`builtin/` 与 `dev/` 等它们的卡来了再建；`app/` 放应用；补丁规则进 `patch/rule/`。规则在 `issue/index.md` 第三节。
  - 新工期 P15（1501–1506）：DevTools 远程调试与 `devtools` 特性、离屏渲染 `offscreen`、`web0_cdp`、视觉脚本、参考应用、十个目标的出图矩阵。DevTools 的剪裁定了：前端的 `devtools_resources.pak` 4.45 MB 随特性开关，默认关；后端的代码约 1.7 MB 留着。
  - Tauri 的调研结论并入 0309、1405、1406、1407：`tauri-bundler`、`tauri-utils`、`cargo-mobile2`、`tauri-macos-sign` 只作参考，它们都绑着 Tauri 的配置与 `serde_json`；`tauri-winres` 可以直接用。
  - 跟进 Chromium 的补丁流程并入 1201：升级后 `--check` 报漂移候选、`--upstream-diff <旧 tag>`、参数有效性检查。提交的规矩在 `issue/index.md` 第七节第 9 条：一卡一提交，纯搬家自成一个提交。
- 脚本清理：`featureMatrixCheck` 在生成文件过期时崩溃而不是报告，已修；`script/build.js` 与 `script/gnGen.js` 共用一张选项表 `GN_SPEC`；失败打印收成 `lib/arg.js` 的 `errExit`。看过没有改的：`lib/host.js` 与 `script/lib/gnArg.js` 的平台表键不同，不算重复；`web0_cfg` 与 `web0_icon` 各自校验裁剪参数是有意的，清单入口从严，库入口对算出来的框放宽一个舍入；`package.json` 里的 `yargs` 来自 `sh/init/package.json` 模板，`@3-/cargo_upgrade` 被 `sh/dist.sh` 用 `bun x` 调。
- 1505 参考应用 `app/sysinfo`，已认领，留在进行中：`sampler.rs` 读主机，速率、内存、进程表的排序与过滤是不依赖主机的纯函数；页面七个文件，没有 `web0:sysinfo` 时用 `ui/mock.js`，接口约定写在它的开头；六个桌面目标 `cargo check` 通过。等 0303、0305、0306 落地后写 `bind.rs`，Android 与 iOS 等 1506。
- 0202 单进程启动与退出：客户端作为完整的嵌入方跑了起来，页面在进程内渲染器里渲染，九次启停的退出码都是 0，双窗口共享一个 host；十二分钟空闲线程数与内存不变，前十分钟累计处理器时间不到 1 秒，第十二分钟采样时有一次 0.55 秒的抬头，来源待查。卡片里有实测记录。0203 之前没有菜单栏，⌘Q 与 ⌘W 不生效。

### 4. 待办

- 提交，由用户来做。工作区里攒着 0201、0202、0301、0107、1402、1403 与 1505 第一段，还有重规划的文档。搬家时工作区里已经有别的卡的改动，「纯搬家提交」做不成了，只能按目录切四个。暂存区里本来就混着各处的记录，所以用 `git commit -- <路径>` 只提交点名的路径；中间三个提交没有单独验证过，只验证过最后的整体。
  ```sh
  git add -A script tool lib && git commit -m "refactor: 构建入口共用选项表，检查器在生成文件过期时报告 (0107)" -- script tool lib
  git add -A embed patch patch.js && git commit -m "feat: 客户端骨架、插件 C ABI 头、单进程多线程启动与退出 (0201, 0202, 0301)" -- embed patch patch.js
  git add -A crate app Cargo.toml Cargo.lock && git commit -m "feat: 清单与图标 crate、插件 SDK 骨架、参考应用，crate 目录分组 (0301, 1402, 1403, 1505, 0107)" -- crate app Cargo.toml Cargo.lock
  git add -A issue README.md i18n todo.md && git commit -m "docs: 重规划、P15 与卡片 (0107)" -- issue README.md i18n todo.md
  git status --short
  ```
- 下一张卡是 0203：`views::Widget` 换掉裸 `NSWindow`、`client.json`、`--window-size`、`--test <html>`、菜单栏（⌘Q、⌘W、编辑菜单），卡片今天补了后三样。
- 关闭按钮那半段没有自动化，留给 0203 的 ⌘W 与人工验收。
- 1505 的 `bind.rs` 等插件 SDK；在那之前客户端里打开的页面用的也是假数据源。
- 五端打包卡之前，被断言锁住的五个参数（`enable_pdf`、`enable_printing`、`enable_extensions`、`safe_browsing_mode`、`enable_swiftshader`）要另立一张补丁卡。
- `embed/client/main.cc` 里 `std::fputs` 的编译告警（`-Wunsafe-buffer-usage-in-libc-call-io`），0201 留下的。
- 旧构建目录 `engine/out/161.0.8207.0-aarch64-apple-darwin-static-4403b9e301a3`（4.9 GB）与 `…-795756fbd946`（1.8 GB）作废，删之前跟用户确认。
- `crate/sdk/plugin_derive` 对 `web0_plugin` 的未使用依赖等 0303 用到后自然消失。

## 2. 新规划的调研笔记

用户的原话：「怎么比较方便的用 js 创建窗口（多线程模式的窗口渲染），怎么设置窗口的模式（需要区分哪些平台有多窗口），怎么设置系统托盘（可以作为演示的动态库，不需要内置），怎么做无边框窗口的拖拽（类似电子宠物）……rust 开发 api 设计（参考 napi rs）」。

状态：这些后来落成了 P13（`issue/todo/13_window_tray_host/`）的六张卡，卡里没有定下来的仍标在「待核实」里。

### 已经核实的源码事实

行号对应 `engine/src` 的 `161.0.8207.0`。

- `window.open` 和 `target=_blank` 走 `WebContentsDelegate::AddNewContents`，新的 `WebContents` 连同 `blink::mojom::WindowFeatures` 一起交给嵌入方，位置和尺寸在里面：`content/public/browser/web_contents_delegate.h:205`。同一个文件里还有 `IsWebContentsCreationOverridden`（`:410`）、`CreateCustomWebContents`（`:427`）、`WebContentsCreated`（`:441`）、`CloseContents`（`:240`）、`SetContentsBounds`（`:244`）、`ActivateContents`（`:215`）、`GetIsAlwaysOnTopPopup`（`:546`）、`GetWindowShowState`（`:563`）、`GetWindowBoundsInScreen`（`:827`）。
- Additional Windowing Controls：`CanUseWindowingControls`（`:551`）、`MinimizeFromWebAPI`、`MaximizeFromWebAPI`、`RestoreFromWebAPI`、`SetResizableFromWebAPI`（`:555` 起），Android 与 iOS 上没有这一组。
- 无边框拖拽有现成机制：页面写 CSS 的 `-webkit-app-region`，Blink 算出可拖拽区域，嵌入方在 `WebContentsDelegate::DraggableRegionsChanged` 收到，转交给原生窗口：`web_contents_delegate.h:903`。
- 窗口的形态开关在 `views::Widget::InitParams`：`TYPE_WINDOW` 是带装饰的窗口，`TYPE_WINDOW_FRAMELESS` 是无装饰的窗口（`ui/views/widget/widget.h:240`）；透明度 `WindowOpacity::kTranslucent`（`:254`），注释写明可缩放的窗口在 Windows 上不能透明（`:365`）；`accept_events`（`:373`）；`z_order` 不取 `kNormal` 就是置顶（`:382`）。`force_show_in_taskbar` 字段已经被删（`:234` 的注释），不进任务栏要另找办法。
- 0202 第 4 条与 0203 第 8 条已经定了多窗口的底子：每个窗口一个 `WebContents`，全部窗口共享同一个 `BrowserContext`，所以至多一个 host。`RenderProcessHost::GetCount()` 在 161 已经没有了，用 `AllHostsIterator()` 数；0202 实测最后一页销毁后 host 自己清掉。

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
- 2026-12-08 的原话：「我们可以创建一个演示应用的crate（你重新整体规划一下目录结构，可以用多层目录，让不同类型内容拆分更加清楚），在各大平台，（3大桌面平台要有arm和x86-64）下用https://crates.io/crates/sysinfo这个跨平台库，做一个跨平台的看系统信息的应用作为demo \n chrome调试、也可以作为可选特性启用，你思考如何剪裁，如何设计优化提交，如何更好的用脚本打patch，这样将来可以跟进chrome的更新而不需要修改太多代码，整体规划，优化，拆分重复代码复用，清理不用的死代码 \n 同时优化交叉编译、离屏渲染的流程（可以拆分crate或者作为特性启用），方便ai自动化开发、用视觉观察、测试 \n 跨平台，我们可以参考tarui的实现，用一些库」。
- 由此定下的：参考应用是一个 crate，`app/sysinfo`，用 `sysinfo` 做跨平台的系统信息面板，目标是三个桌面平台各有 arm64 与 x86-64，再加 Android 与 iOS；Chrome 调试做成可选特性 `devtools`；跟进 Chromium 的更新靠脚本打补丁，少改代码；交叉编译与离屏渲染做成便于 AI 自动化开发、视觉观察与测试的流程，可以拆 crate 也可以做成特性；跨平台参考 Tauri 的实现，用得上的库直接用。
