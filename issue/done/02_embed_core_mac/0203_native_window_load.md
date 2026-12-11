# 0203 原生窗口与页面加载：本地文件或网址

> 2026-12-09 后续修订：`new_window` 配置已删除，页面 `window.open` 一律返回 `null`，新窗口由启动脚本的 `new_window` 事件接管（1604）。见 `0207` 与 1602。

目标包: embed
目标文件: ./embed/client/config.h, ./embed/client/config.cc, ./embed/client/window.h, ./embed/client/window.cc, ./embed/client/browser_main_parts.h, ./embed/client/browser_main_parts.cc, ./embed/client/browser_client.cc, ./embed/client/content_main_delegate.cc, ./embed/client/main.cc, ./embed/platform/native_window.h, ./embed/platform/mac/window_mac.mm, ./embed/platform/mac/menu_mac.h, ./embed/platform/mac/menu_mac.mm, ./embed/platform/mac/window_mac.h, ./embed/BUILD.gn
前置依赖: 0202

## 一、闭环目标

`web0 <路径或网址>` 打开一个没有工具栏的原生窗口并加载页面；不带参数时读可执行文件旁边的 `client.json`。窗口的尺寸、形态、标题、菜单栏、错误页与多窗口在 macOS 上做完整，命令行能定窗口的尺寸与形态，`--test` 让页面把结果写到标准输出，供后续各卡做端到端验证。渲染、输入法、快捷键与焦点在 macOS 上逐项验证。

## 二、核心设计与规范要求

1. 窗口宿主按平台分开，各照 content_shell 的平台委托。macOS 是 `NSWindow` 加页面的原生视图（`./engine/src/content/shell/browser/shell_platform_delegate_mac.mm:132`、`:222`），这正是 0202 已经跑起来的形态，本卡把它做完整：尺寸、标题、最小尺寸、全屏行为与关闭的时序，不换成 `views::Widget`。`views::Widget` 是 Linux 与 Windows 的宿主（`./engine/src/content/shell/browser/shell_platform_delegate_views.cc:373`），归 0801 与 0901。理由在总纲第八节第 33 条：macOS 上 content_shell 自己也不用 Views，这个构建里 mac 没有 Aura，`//ui/views` 也不在客户端的链接闭包里。合成走 IOSurface 加 CAMetalLayer 加 Dawn Metal。首次创建 `WebContents` 之前初始化 `display::ScopedNativeScreen`。
2. 平台接口是 `NativeWindow`：`Create` 收页面的原生视图、`NativeWindowOptions`（内容区尺寸、最小尺寸、无边框、全屏）、初始标题与观察者，其余是 `Close`、`SetTitle`、`Activate`、`SetFullscreen`。观察者收两件事：窗口关了（调用发生在原生关闭的调用栈里，拥有者投递到消息循环的下一轮再放手），窗口被客户端以外的手带出了全屏。macOS 的实现是 `Web0Window : NSWindow <NSWindowDelegate>`，自己当自己的 delegate；`releasedWhenClosed` 为假，窗口由客户端持有；要全屏的窗口用 `toggleFullScreen:`。无边框的窗口重写了 `canBecomeKeyWindow`：AppKit 规定 borderless 的窗口缺省不能成为 key window，不重写页面就收不到键盘。全屏的最终尺寸以页面自报为准，原因在第 13 条。
3. 界面只有内容区，没有地址栏、书签与标签页。`window.open` 与 `target=_blank` 走 `WebContentsDelegate::AddNewContents`：//content 已经建好的 `WebContents` 交给客户端，`Window::Adopt` 给它套上窗口。新窗口的尺寸取 `feature.bounds`，按第 5 条的上下限钳制，页面没写的那一边取配置的窗口尺寸。写没写看 `has_width` 与 `has_height`，不看值：//content 对没写的那一边给 0，页面写 `width=0` 时给的也是 0，靠值分不出来；`gfx::Size::IsEmpty()` 更不行，它任一边为 0 就是真的，第二轮审查后曾经因此把只写一边的请求整段丢掉。新窗口一律带标题栏，不继承配置的无边框：页面没法给自己没建的窗口画边框。它也不全屏。`was_blocked` 按契约可以为空（页面保留 opener 时 //content 传的就是空），未阻塞时不写：审查前这里无条件写 `false`，普通的 `window.open` 会崩。配置的 `new_window` 为假时 `IsWebContentsCreationOverridden` 返回真，//content 不建窗口，页面从 `window.open` 拿到 `null`。1602 把它换成统一的去向策略（http(s) 交给系统浏览器，主脚本可以接管）。
4. 配置文件 `client.json`，用 `base::JSONReader` 解析（允许注释），字段：
   - `name`：客户端名，是窗口标题的缺省值，也进菜单；进 User-Agent 时只留下字母、数字、`.`、`_` 与 `-`，删完为空用 `web0`。
   - `start`：相对配置文件的本地路径，或一个网址。是 `.js` 或 `.mjs` 脚本时由 1604 的主脚本运行时接管，本卡只处理页面与网址。
   - `app`：映射成 `app://` 的本地目录（0205）。
   - `plugin_li`：插件名称或库路径列表。写插件名按 `<可执行文件目录>/plugin/<名字>/libweb0_<名字>.<后缀>` 查找（Windows 无 `lib` 前缀，iOS 为随包 framework）；写路径则相对 `client.json`。`window` 与 `app` 是内置模块，不用写。
   - `plugin_scheme`：ESM 按需导入的协议名，默认 `web0`（页面以 `import { ... } from 'web0:<插件>'` 导入）。本卡不向 `globalThis` 挂任何东西；内置模块由 1603 以 `import` 提供。
   - `origin_li`：允许导入插件的来源列表。
   - `window`：尺寸、全屏、无边框。形态字段由 1604 再扩。

   最后四项本卡只读取与保存，0205 与 0302 接入之后才生效。命令行参数优先于配置文件：位置参数覆盖 `start`，`--window-size`、`--fullscreen`、`--frameless` 覆盖 `window`。配置在 `PreBrowserMain()` 里读，只有浏览器进程走这里；读不了或有错时不起窗口，退出码 `2`，原因写在标准错误输出的一行 `web0: <文件>: <原因>` 里。一个字段类型不对也是错，错误累积后一并报出。
5. 开关的值有两种写法，`--config=<文件>` 与 `--config <文件>`。`base::CommandLine` 只认前一种，后一种被它拆成一个空开关加一个位置参数，而且在它内部开关与参数是分开存的，读不出谁挨着谁。所以 `main()` 把进程拿到的原始 `argv` 存一份，客户端按它取开关后面那一个参数，再把它从位置参数里摘掉；那个位置上是另一个开关时不算取值，`--` 之后的一切都不是开关。带值的三个开关是 `--config`、`--test` 与 `--window-size`。开关的值按 UTF-8 读（`GetSwitchValueUTF8`）：`GetSwitchValueASCII` 对带中文的路径返回空。Windows 上 `main()` 拿到的 `argv` 是系统代码页的字节，`SetArgv` 在那里改读 `GetCommandLineW()` 的 UTF-16 命令行；这条分支还没有编过，随 0901 的 Windows 构建验证。`--window-size` 写成 `1024,768` 或 `1024x768`，每边至少 400 与 300，至多 16384：下限是 `contentMinSize`，上限挡住页面或命令行要一张超大的后备缓冲。页面向 `window.open` 要的尺寸同样按这两个限钳制，AppKit 的最小尺寸只管用户拖拽。
6. 本地文件走 `file://` 直接加载，默认遵守 Chromium 的同源策略，页面不能 `fetch` 别的本地文件。`file://` 的源是 null，ES 模块被 CORS 拦下（总纲第八节第 31 条），所以这条只保证单文件页面；多文件的应用走 0205 的 `app://`，不给页面打开 `allow_file_access_from_file_urls`。
7. HiDPI 与屏幕变化不需要客户端参与：`RWHVCocoa` 自己监听通知并推给 Blink。不要另写同步逻辑，重复通知会造成双重缩放。
8. macOS 上按 `RWHVCocoa` 的入口逐项验证：中文输入法的候选、删除与上屏；Cmd+C、V、X、A、Z；点击与 Tab 切换焦点；双指滚动。
9. 菜单栏用代码建，样板是 `content/shell/browser/shell_browser_main_parts_mac.mm`，在 `PreCreateMainMessageLoop()` 里建：应用菜单（隐藏、退出 ⌘Q）、文件（关闭 ⌘W）、编辑（撤销、重做、剪切、拷贝、粘贴、全选）、窗口（最小化、缩放、前置全部窗口）。macOS 的快捷键靠菜单项的按键等价物分发，没有菜单栏时 ⌘Q、⌘W 与 Cmd+C/⌘V 都不生效，0202 的客户端因此只有关窗按钮与 Dock 的退出可用。带 ⌘ 的按键先由 `RenderWidgetHostViewCocoa` 的 `performKeyEquivalent:` 交给页面（前提是它是 key window 的首响应者），页面没处理的经 `WebContentsDelegate::HandleKeyboardEvent` 回到客户端，客户端交给 `[NSApp.mainMenu performKeyEquivalent:]`。⌘Q 走 0202 的退出处理，⌘W 走关窗。⌘W 的菜单项连的是 `Web0Window` 自己的 `closeFromMenu:`，不是 `performClose:`：那一个要窗口带关闭按钮，无边框的窗口没有，AppKit 不认可这个动作，菜单项对它是灰的，硬调用只响一声、窗口不关。`closeFromMenu:` 与它一样先问 `windowShouldClose:`，传的也是窗口自己，再关。菜单项的动作是一个选择子，`window_mac.h` 声明它；构建开着 `-Wundeclared-selector`，菜单文件要导入这个头。最小化与缩放两项照连 `performMiniaturize:` 与 `performZoom:`，无边框的窗口上同样是灰的。
10. `WebContentsDelegate` 与 `WebContentsObserver` 接住加载失败、渲染器无响应与崩溃后的恢复、全屏、鼠标锁。加载失败在 `DidFinishNavigation` 里接，看 `NavigationHandle::GetNetErrorCode()`：`DidFailLoad` 是渲染进程一侧的信号，浏览器进程发起的导航（命令行给的网址、重试链接）失败时不到那里，窗口会停在 //content 的空白错误页上。错误页是一张 `data:` 页面，写明网址与原因，带重试链接，经 `GetWeakPtr()` 投递到消息循环的下一轮去加载，不在导航结束的调用栈里再发起导航；//content 已经提交了空白错误页时替换那一条历史，否则开新的一条。`ERR_ABORTED` 与子框架不算失败。渲染器无响应只记日志（0204 接入界面处理）；渲染器异常退出时也换上错误页，不去重载同一个页面。全屏照 content_shell：切原生窗口的 `toggleFullScreen:`，再 `SynchronizeVisualProperties()` 让页面知道屏幕变了；页面退出全屏与用户用系统菜单退出全屏是两个方向，各走各的，不互相触发。鼠标锁直接批准（0204 再接权限）。
11. 多窗口：每个窗口一个 `WebContents`，共享同一个 `BrowserContext` 与单 host，这是 0202 退出顺序的前提。窗口标题跟着文档标题走（`TitleWasSet`），页面没有标题时用 `name`。
12. 测试模式 `--test=<页面或清单>`，也可以写成 `--test <页面>`。页面写到控制台的内容转到标准输出，一行一条：`<级别>: <内容> (<网址>:<行号>)`。给页面时不读清单；给 `.json` 时按清单启动，1604 之后主脚本照跑。这个模式下客户端在 `PreBrowserMain()` 里自己追加 `--disable-backgrounding-occluded-windows` 与 `--disable-renderer-backgrounding`，都早于它们被读到的地方：窗口开在当前不可见的空间时系统把它当作遮挡，Chromium 会节流到不出帧，截到的是空白（0202 实测），而 1502 的离屏渲染落地之前，自动化验证要靠真实的窗口出帧。
13. 窗口尺寸以页面自报的为准，不以窗口服务器的数字为准。锁屏期间（`CGSessionCopyCurrentDictionary` 的 `CGSSessionScreenIsLocked` 为真，前台是 loginwindow）系统把桌面上的窗口按 0.9 报告给窗口服务器，1024×800 成了 922×721，并且拒绝截取窗口图像（`screencapture -l` 报 could not create image from window）；同一时刻页面里的视口与外框不变。解锁后数字自己回去。0202 记的那次缩小就是它，客户端里没有要改的地方，也不该在代码里硬顶回去。自动化验证因此用 `--test` 页面里的 `innerWidth`、`outerWidth` 量尺寸。

## 三、测试

- 三种启动各一例：本地文件、网址、只有配置文件。
- 加载含 CSS 动画与输入框的页面，人工或截屏验证清晰度与 Retina；切换外接显示器分辨率后缩放仍正确。
- ⌘W 关掉最后一个窗口后退出，⌘Q 关掉全部窗口后退出，退出码与日志和 0202 的相同。
- 测试模式 `--test <页面或清单>`：页面把结果写到标准输出，脚本比对，供后续各卡做端到端验证。给页面时不读清单；给清单时按清单启动，1604 之后主脚本照跑。
- 窗口尺寸守得住：配置或 `--window-size` 给多大，窗口就是多大。0202 收尾时遇到过一次窗口被缩成 922×721，原因见第 13 条，本卡接手之后复核了。
- 加载失败有错误页；页面开新窗口、页面关自己的窗口、配置禁止开新窗口。

2026-12-09 实测，构建键 `161.0.8207.0-aarch64-apple-darwin-9b9d4e316b28`。最后一次构建是三轮审查修改之后的：没有编译告警，`gn check //web0:web0_client` 输出 `Header dependency check OK`，`./test.sh` 通过。上面的用例除了三例都在它上面复测过：`--fullscreen` 的几何（量过之后没有改到它经过的代码）、按窗口截图量清晰度（复测时会话锁着，系统拒绝截图）、前台的真实按键。窗口尺寸都取页面自报的 `innerWidth`、`outerWidth`，原因见第 13 条。

- 三种启动都出画面、退出码 0：本地文件 `web0 app/index.html`；网址 `web0 http://127.0.0.1:18765/keys.html`；配置 `web0 --config=<client.json>`，以及把 `client.json` 放到可执行文件旁边后不带参数启动（克隆了一份 bundle 测的）。配置的 `name` 写 `Pet Demo`、`window` 写 640×480 时，窗口是 640×512、内容区 640×480，标题先是 `Pet Demo`，页面加载后是 `Pet Demo 页面`。
- 尺寸：默认 inner 1024×768、outer 1024×800；`--window-size=500,400` 是 500×400 与 500×432，标题栏 32 点；再加 `--frameless`，窗口与内容区同为 500×400。页面用 `window.open` 要 420×320，得到 420×320 的窗口（外框 420×352）；要 30000×20000，被 AppKit 约束到屏幕的可用区域 1728×994。
- `--fullscreen`：用调试器读 AppKit，窗口的 style mask 是 16399（含 `NSWindowStyleMaskFullScreen`），框架 1728×1084，顶上 33 点是 AppKit 的 `NSToolbarFullScreenWindow`；页面自报 inner 与 outer 都是 1728×1084。
- 配置有错的七种都是不起窗口、退出码 2、原因写在标准错误输出的一行里：字段类型不对、不是 JSON 对象、文件读不了、`--window-size` 太小、写成单词、大到 99999、`--test` 没给页面。带 UTF-8 BOM 的文件照常解析。两条错误写在同一行：`--test` 没给值，`--config` 指向读不了的文件，退出码 2，标准错误输出是 ``web0: <文件>: `--test` wants a page or a file of a config; cannot be read``。
- 开关的两种写法九例：`--test=<网址> --config <文件>`、`--test=<网址> --window-size <尺寸>`、`--test <网址> --window-size=800x600`、页面在开关之前（`web0 <页面> --window-size <尺寸>`）、页面之后跟着不带值的 `--config`（什么都不取）、`--window-size <尺寸>` 写错时退出码 2、`--config` 后面跟的是另一个开关、`--` 之后的 `--config` 当作一个页面参数。
- 开关的值带中文：`--config=<中文路径>`、`--config <中文路径>`、`--test=<中文路径>` 三例都加载了，前两例窗口按配置是 700×500。
- User-Agent：配置的 `name` 是 `Pet Demo` 时，`navigator.userAgent` 里是 `PetDemo/0.1.0 Chrome/161.0.0.0`，品牌列表是 `PetDemo/0 Chromium/161 Not;A=Brand/24`。
- 错误页四种：命令行给不存在的文件、连不上的网址；页面里跳到连不上的网址、跳到不存在的本地文件。窗口标题分别是 `nowhere.html did not load`、`127.0.0.1 did not load`，日志是 `web0: <网址> did not load: net::ERR_FILE_NOT_FOUND` 或 `ERR_CONNECTION_REFUSED`。
- 页面开窗与关窗：没有用户手势 `window.open` 也开窗，这个嵌入方里没有弹窗拦截。页面用 `window.close()` 关自己开的窗口走 `CloseContents`；开启方与两个新窗口依次关闭时，日志是 `2 window(s) left`、`1 window(s) left`、`0 window(s) left`，host 始终是 1 个。配置 `new_window` 为假时两次 `window.open` 都返回 `null`。
- 页面只写一边，或者写 0：`width=500` 得到 500×768，`height=250` 得到 1024×300（抬到下限），`width=120` 得到 400×768（抬到下限）；`width=0` 也算写了，主窗口是 `--window-size=600,500` 时得到 400×500，`height=-50,width=700` 得到 700×300，什么都不写得到 600×500。配置是无边框的 700×500 时，前三个是 500×500、700×300、400×500，都带标题栏，外框各多 32 点。
- 清晰度：用 `--test` 启动含 CSS 动画、输入框、1 像素细线与中文的页面，按窗口编号截图。1372×1116 像素对应 640×512 点的窗口，是 2 倍；细线每根 2 像素、边缘干净，中文笔画清晰。
- 帧率：CSS 动画加滚动的页面跑 4 秒，119 fps（这块屏是 120 Hz），两帧间隔的 p95 是 9 毫秒，最大一次 37 毫秒，在开头。
- 真实按键，客户端在前台时投给它的进程：⌘Q 关掉两个窗口后退出码 0；⌘W 关掉最后一个窗口后退出码 0；字符经输入法写进了输入框（两次得到 `3k` 与 `ok`）。关窗与退出的日志和 0202 相同。这是第三轮审查之前量的，之后 ⌘W 的菜单项换了动作，新动作只在后台核对过，见下一条。
- 审查抓到的崩溃在修复之后复测：普通的 `window.open` 不再崩，见第 3 条。
- 无边框窗口上的 ⌘W：客户端留在后台，用调试器读菜单栏，「Close Window」的动作是 `closeFromMenu:`，按键等价物是 `w`；无边框的窗口认可它，对 `performClose:` 不认可。把动作沿窗口的响应链送过去，窗口关闭，客户端退出，退出码 0。带标题栏的窗口两个动作都认可，结果相同。

留给人工的，都要客户端在前台或动到用户的输入法与剪贴板，自动化三次守候里两次被用户的操作打断，就不再抢前台了：

- ⌘W 关掉页面开出的窗口；无边框窗口上真实按下的 ⌘W。两者从菜单项到窗口这一段都在后台用调试器核对过（见上），代码路径与带标题栏的主窗口是同一条，那种窗口上的 ⌘W 用真实按键验过。
- Tab 切换焦点、双指滚动、Esc 退出全屏。
- 中文输入法的候选、删除与上屏；真实的 Cmd+C、V；切换外接显示器的分辨率后缩放是否正确。

自动化时踩到的事实，后面的卡会再用到：

- 锁屏时窗口服务器把窗口按 0.9 报告并拒绝截图，见第 13 条。判断会话有没有锁用 `CGSessionCopyCurrentDictionary` 的 `CGSSessionScreenIsLocked`。
- `toggleFullScreen:` 会顺带激活应用，带 `--fullscreen` 的测试会在用户面前开一个全屏空间。
- 应用不在前台时 `[NSApp keyWindow]` 是 nil，`makeKeyWindow` 改不了，`[NSApp sendEvent:]` 也不把按键分发给它。后台能验的是从菜单项到窗口这一段：读菜单项的动作，问窗口 `validateMenuItem:`，再把动作沿响应链送过去（`tryToPerform:with:`）。
- 给 `NSWindow.contentView` 换一个比窗口大的视图，窗口不变大，是视图被改成窗口内容区的尺寸。查弹窗尺寸时以为是 AppKit 把窗口放大到了视图的尺寸，用一个不上屏的小程序试过，不是。
- 调试器里按 AppKit 的方法名下断点可以（如 `-[NSWindow _setFrameCommon:display:stashSize:]`），按客户端的 C++ 符号名下解析不上，二进制里没有调试符号。
- 投给进程的按键在应用不是前台时被丢弃。应用成为前台之后，头几秒的按键没有到达页面，两次实测约 2.5 秒与约 5 秒，日志里同时有 `error messaging the mach port for IMKCFRunLoopWakeUpReliable`，当时选中的输入法是搜狗拼音。真实用户的输入有没有这个延迟没有确认。这台机器的搜狗拼音还自带一张键盘布局，`u i o p` 一排的键码对应数字，按美式键码投键时要给事件附上字符。
- 一个来源没有查明的 500×500 无名窗口，只在按键进了页面的输入框之后出现过两次：在屏幕左下角 (0,617)，不在屏上，持有者是客户端进程。//content 里没有建这种窗口的代码，没有再往下追。

## 四、相对参考路径

- `./engine/src/content/shell/browser/shell.cc`
- `./engine/src/content/shell/browser/shell_platform_delegate_mac.mm:57`
- `./engine/src/content/shell/browser/shell_platform_delegate_mac.mm:129`
- `./engine/src/content/shell/browser/shell_platform_delegate_mac.mm:222`
- `./engine/src/content/shell/browser/shell_platform_delegate_mac.mm:289`
- `./engine/src/content/shell/browser/shell_platform_delegate_mac.mm:300`
- `./engine/src/content/shell/browser/shell_platform_delegate_views.cc:373`
- `./engine/src/content/shell/browser/shell_browser_main_parts_mac.mm:22`
- `./engine/src/content/browser/web_contents/web_contents_view_mac.h:52`
- `./engine/src/ui/display/screen.h:269`
- `./engine/src/content/browser/web_contents/web_contents_view_mac.mm:494`
- `./engine/src/content/app_shim_remote_cocoa/render_widget_host_view_cocoa.mm:2087`
- `./engine/src/content/app_shim_remote_cocoa/render_widget_host_view_cocoa.mm:2142`
- `./engine/src/content/app_shim_remote_cocoa/render_widget_host_view_cocoa.mm:2896`
- `./engine/src/content/browser/renderer_host/render_widget_host_view_mac.mm:672`
- `./engine/src/content/public/browser/web_contents_delegate.h:196`
- `./engine/src/content/browser/web_contents/web_contents_impl.cc:6269`
- `./engine/src/content/browser/renderer_host/render_frame_host_impl.cc:11183`
- `./engine/src/content/app_shim_remote_cocoa/render_widget_host_view_cocoa.mm:1504`
- `./engine/src/base/command_line.cc:653`
- `./engine/src/ui/gfx/geometry/size.h:69`
- `./engine/src/third_party/blink/public/mojom/window_features/window_features.mojom:30`
- `./engine/src/build/config/compiler/BUILD.gn:2012`

## 五、验收标准与执行命令

- macOS arm64 客户端：三种启动都出画面，60fps 滚动无明显掉帧，中文输入可上屏，Cmd+C/V 可用。
- `bun script/build.js` 构建无告警，`gn check //web0:web0_client` 输出 `Header dependency check OK`。
- `./test.sh` 通过。
