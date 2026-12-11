# web0 交接待办

写给接手的 AI。本文只留当前状态、待办与接手必须知道的事；已完成的历史看 `git log`、`issue/done/` 与各卡。

## 0. 接手须知

- 仓库在 `/Users/z/git/ui/web0`，原名 `blink_webview`，不要再用旧路径。AtomGit 项目是 `net3/web0`，远端 `git@atomgit.com:net3/web0.git`，分支 `main`。
- 先读 `AGENTS.md`、`issue/index.md`、`issue/todo/README.md`。架构、已核实的不成立假设、卡片格式都在里面；卡片格式的判定逻辑在 `tool/lib/issueCard.js` 与 `tool/lib/planCheck.js`。
- 当前分支 `dev`，HEAD `8e827ea`；之后的 0208、0302、1301、1408、1601、1606、1607、1608 等改动都还没提交、没推送，`git status` 里有 60 多个已改文件和一批新文件。提交只在用户开口时做，按卡切。
- `issue/` 是当前设计的唯一来源：先读 `issue/index.md` 第十节与 `issue/todo/README.md` 的工期表，再读要接的卡。
- 卡片的状态目录是 `todo`、`ing`、`done`、`reviewed`：`done` 是做完等人审查，`reviewed` 是审查过的。`issue/todo/README.md` 的计数表由 `bun tool/issuePlanCheck.js` 核对。
- `engine/src` 相对上游 tag 只差 19 条补丁（`bun patch.js --check`），里面的软链是 `engine/src/web0 -> ../../embed`。

除 `AGENTS.md` 之外必须守的规矩，都是踩出来的：

- 文档只跑 `bun x mdt`，仓库根和每个 crate 目录各跑一次，生成 `README.md`。不跑 `i18n-site`。
- 不在仓库根跑 `bun fmt`，它会把 `engine/src` 也格式化。提交钩子会跑 `bun fmt --staged --write`，手动格式化也用这一条，或者只点名要格式化的文件。
- ninja 构建在跑的时候不改 `engine/src`，也不改 `embed/`。构建只用 `bun script/build.js`。构建会替换包里的可执行文件，客户端在跑测试的时候不构建。
- 构建只用 `engine/src/third_party/ninja/ninja`。`third_party/depot_tools/ninja` 是包装脚本，会回退到 PATH 上的版本，两版的 `.ninja_log` 格式不同，混用会触发全量重编。
- 测试只走 `./test.sh`。`bun test` 带目录参数是子串匹配，会把 `engine/` 里 Chromium 自带的测试扫进来；自己点名目录时必须带 `--path-ignore-patterns='engine/**'`，`bun test patch` 这样也不行。
- 定位代码先 `./search.sh "<符号>"`，它不索引 `engine/src`，那里直接 grep。
- 代码注释英文，回复中文。只有用户要求时才提交和推送。
- 不要抓全屏截图，用户在用这台机器。要看客户端的窗口，按窗口编号抓：`screencapture -x -l <编号> <文件>`，编号用 CGWindowList 按应用名 `web0` 取，按「宽度大于 300 点」找窗口，不把尺寸写死。
- 前台应用全屏时，新起的窗口开在桌面上，不在可见的空间里，系统把它当作遮挡，Chromium 就节流到不出帧。自动化验证带上 `--disable-backgrounding-occluded-windows --disable-renderer-backgrounding`。
- 结束客户端用 `osascript -e 'tell application id "org.web0.client" to quit'`，它会报 -128「用户已取消」，这是 0202 有意的结果，进程照常退出。界面脚本（System Events）在这台机器上没有辅助功能权限，点关闭按钮只能人工做。
- 测试脚本里等子进程用 `wait <pid>`。不带参数的 `wait` 会把被测的客户端自己也等上，0202 因此有一个客户端空跑了一百多分钟。
- 调试器挂得上客户端：`lldb --batch --wait-for -n web0 -s <命令文件>` 在进程启动时停下；`sample <pid> <秒> <毫秒间隔> -mayDie -file <文件>` 采全部线程的调用栈，空闲的线程每个采样点都记，要看的是栈顶不在等待类系统调用上的那几个。AppKit 没有调试符号，读参数先 `expr -l objc -- @import AppKit` 再 `po`，内联的 `NSStringFromRect` 不能调，用 `[NSValue valueWithRect:]`。
- 用 Write 整个重写脚本文件后要看一眼可执行位，`script/build.js` 这样丢过一次。
- 提交钩子末尾有一句 `git add -u`，会把所有已跟踪文件的改动都放进暂存区。按卡拆提交时要绕开钩子（`git commit --no-verify`），再手动跑钩子里那几步：`bun fmt --staged --write`、`cargo +nightly fmt --check`、`codegraph sync`。跨卡的文件（如 `issue/todo/README.md` 的计数表）用 `git hash-object -w` 加 `git update-index --cacheinfo` 放一个只含本卡那几行的中间版本进暂存区。
- 后台跑的命令，退出码先存下来再打印摘要：`bun script/build.js > 日志 2>&1; code=$?; …; exit $code`。末尾接一条 `tail` 或 `grep`，失败会被报成退出码 0，0203 有一轮拿旧二进制白测了一次。
- 应用不在前台时 `[NSApp keyWindow]` 是 nil，`makeKeyWindow` 改不了，`[NSApp sendEvent:]` 也不把按键分发给它。要验「菜单项到窗口」这一段，调试器附加之后读菜单项、问窗口 `validateMenuItem:`，再把动作沿窗口的响应链送过去（`tryToPerform:with:`）。表达式里给消息接收者写明类型（`(NSWindow*)`、`(NSMenuItem*)`），`objectAtIndex:`、`itemWithTitle:` 这类返回值不带类型，不写明会报 no known method。
- 批量脚本跑之前先确认每个用例都有收尾，也不要把会留下客户端的脚本接进管道。0203 复测时 `batch3.sh` 只结束了四个用例里的两个，又接在管道上，两个客户端留在后台，命令挂了五分钟。
- 用户在用这台机器的时候不要把 web0 激活到前台。0203 里守候了三次「空闲 30 秒再激活」，两次被用户的操作打断，还开过几秒全屏。需要前台才能验的留给人工，卡片里写清楚。
- 锁屏时窗口服务器把桌面上的窗口按 0.9 报告（1024×800 报成 922×721），并且拒绝截取窗口图像，页面里的视口不受影响。判断会话有没有锁读 `CGSessionCopyCurrentDictionary` 的 `CGSSessionScreenIsLocked`；量窗口尺寸用 `--test` 页面自报的 `innerWidth`、`outerWidth`。
- `toggleFullScreen:` 会顺带激活应用，带 `--fullscreen` 或让页面进全屏的用例等于在用户面前开一个全屏空间。
- 客户端现在还不认 `--remote-debugging-port`：`//content` 里远程调试服务要嵌入方自己启动，归 1501。
- 一次只跑一个客户端。`osascript … quit` 只送到其中一个；启动客户端的脚本不要接管道，客户端继承了管道的写端，管道要等它退出才结束。每个用例都写上收尾。
- 用 `CGEvent.postToPid` 投按键：应用不在前台时被丢弃；成为前台后头几秒的按键没有到达页面（0203 的卡片里记了）；这台机器选中的输入法是搜狗拼音，它自带的键盘布局把 `u i o p` 一排键码对应数字，按美式键码投键要给事件附上字符。
- 这台机器的 `cargo` 是 kache（编译缓存）的垫片。`./sh/clippy.sh` 带的 `--fix` 走 `cargo fix` 的路径，会偶发挂死：充当 rustc 包装器的进程停在 `recvfrom` 上，没有 rustc 在跑，处理器的占用是 0（2026-12-09 遇到一次，同样的命令此前两次都过了）。判断办法是看 `ps` 里 `bin/cargo /Users/z/.rustup` 开头的进程有没有子进程。挂住了就结束它，把 `kache/shims` 从 PATH 里摘掉再跑，仍然跑的是 `./sh/clippy.sh`：
  ```sh
  PATH=$(echo "$PATH" | tr ':' '\n' | grep -v kache/shims | paste -sd: -) ./sh/clippy.sh
  ```
  不要去动 kache 的守护进程，那是用户的。
- 界面层按层拆，不按平台拆（总纲第三节第 11 条）：判定在 `embed/rust/`，接 `//content` 在 `embed/client/`，平台代码一个平台一个目录 `embed/platform/<平台>/`，由 GN 选文件；`embed/client/` 里不写平台的条件编译。右键菜单、JS 对话框、查找不做界面，是用户 2026-12-09 定的（第 3 节）。要加界面之前先问：`//content` 有没有缺省就够用的去处。
- GN 构建里的 Rust 只能用 `engine/src/third_party/rust/` 里已有的 crate（没有 `objc2`、`jni`、`gtk`），所以界面代码现在只能是 C++、ObjC 或 Java。
- Electron 的浅克隆在 `/tmp/electron-src`，只读参考，机器重启后可能就没了。`./search.sh` 索引不了它，只能 grep。
- `BUILDFLAG(X) && …` 写在一个条件里，特性关闭的构建会报 `-Wunreachable-code` 告警，要写成 `#if BUILDFLAG(X)`。默认构建没有告警，不代表关掉特性后也没有：特性关闭的构建要另编一次看。
- 特性关闭的构建：把默认输出目录用 `cp -Rc` 克隆一份到 `engine/out/<build_key>/`（`build_key` 由 `bun script/build.js --features <列表> --dry-run` 给出，列表是默认构建的特性表去掉要关的那几个），再 `bun script/build.js --features <列表>`，增量只编受 buildflag 影响的几个文件。测完删掉克隆目录。
- 测试窗口可能出现在用户正在看的桌面上。`run.sh` 会打印每个窗口的 `on=`：`on=true` 就在用户眼前，这时不要开面板（sheet、对话框），用例越短越好。0204 有一轮对话框验证结果自相矛盾（面板被按了 OK、窗口被关掉，驱动脚本都没做这两步），最可能就是用户点了它。
- 用户发消息会打断正在跑的 Bash，被中断的用例可能留下客户端。动手前先 `ps -axo pid,command | grep web0.app/Contents/MacOS/web0`，有就照 `end.sh` 的办法收掉。
- lldb 表达式的几条：变量名不能和已有符号同名（`one`、`d` 都会报警），用 `entry`、`text` 这类；要读出 NSString，就让最后一条语句是 `(NSString *)[x copy]`；`performSelector:` 的选择子写错会抛 ObjC 异常，表达式被中断，进程照常；步骤的时间记在单独的文件里，别混进 `steps.txt`（`point.py` 读它的第二列）。
- zsh 里 `set -- $var` 不按空格分词。批量用例别用 `"名字 网址"` 的字符串循环，用 `名字|网址` 再切，或者写 bash 数组。
- 不需要界面的对话框：`WebContentsDelegate::ShouldSuppressDialogs` 回真，`//content` 自己回答，客户端不用 `JavaScriptDialogManager`。右键同理：不实现 `GetWebContentsViewDelegate` 就没有菜单。
- 子代理审查要写明只读、不构建、不碰测试目录；它在跑的时候不要改它正在看的文件。
- Rust 的两条：`Rule.allow_li` 借着名单的 `Vec`，不能边 `push` 边存切片（E0502），先读一遍、存下拥有的名单，再建一遍规则；`mojo::StructPtr` 的 `back()` 返回的是指针，要解引用才能绑定到引用。
- 审查、调研、读一大片代码都用开子代理：给它要读的文件与规范，要它按严重程度给可执行的修改；它在跑的时候不改它正在看的文件。不要给子代理派要它自己再开子代理的活。
- `std::string_view` 不能指着 `base::UTF16ToUTF8` 这类返回临时 `std::string` 的结果，clang 报 `-Wdangling-gsl`，是真问题，不是可以略过的告警。
- 只有真面板才走得到的代码（文件对话框对 `accept` 的解析）没法在测试模式里跑到：临时加一行日志、重建、在 `--test` 下点一遍，验完删掉日志再重建。别为此开真的面板，用户在用这台机器。

### 开发流程（接手就照这个走，每一步都开子代理）

1. 先读 `./skill/rust.md`，写脚本再读 `./skill/js.md`。代码注释英文，回复中文。
2. 认领下一张卡：从 `issue/todo/<工期>/` 里挑，把卡移到 `issue/ing/<工期>/`，同步工期 README 里的链接与 `issue/todo/README.md` 的计数行。计数由 `tool/issuePlanCheck.js` 核对，它不过就是没对上。
3. 动手前开一个子代理做调研：让它按卡上的问题读上游源码，把钩子的名字、行号、默认行为核清楚，写成结论交回来。卡里的“待核实”要在写代码之前清掉。
4. 写代码：判定放树内 Rust crate（`embed/rust/`），接 `//content` 的放 `embed/client/`，窗口系统按平台分目录由 GN 选文件。平台差异不进 `embed/client/`。
5. 构建与依赖：客户端不在跑的时候才构建；构建用仓库里的脚本；`gn check` 看头文件依赖，`check_includes_strict` 会要你去加对应的直接依赖。
6. 测试：先 `./test.sh`，再端到端。端到端只能给 `--test` 一个启动脚本：脚本自己 `import { open } from 'web0:window'` 开窗口，页面写到控制台的东西转成标准输出再断言。不激活到前台、不抓全屏，测试窗口可能就开在用户眼前，用例越短越好。
7. 开子代理审查：只读、不构建、不碰测试目录。要它读代码规范，按严重程度给问题（文件与行号、为什么、怎么改），不要泛泛的总结。按结果改，重建、复测，`./test.sh` 与 `./sh/clippy.sh` 再跑一遍。
8. 文档：读 `./skill/doc.md`，先改 crate 的 `i18n/zh/README.md`，再生成 `README.md`；根 README 同样先改中文再生成。卡片按实际实现修订，别留计划时的口径。
9. 归档：卡移到 `issue/done/`，链接与计数同步，`issuePlanCheck`、`issueRefCheck`、`featureMatrixCheck` 三个都是 0 错误。
10. 提交：只在用户开口时提交。提交在 `dev` 分支上，不推送。钩子末尾的 `git add -u` 会把所有改动都吞进暂存区，按卡提交要绕过钩子，再手动做它那三步：格式化暂存的、检查 Rust 格式、同步索引。
11. 收尾：不留客户端、调试器、后台服务；测试用的本地服务用完就停。

## 1. 当前状态

- 分支 `dev`，HEAD `8e827ea`。2026-12-10 的改动全部未提交：入口改成只收 JS、删除 `client.json` 与 `web0_conf`、0302 插件宿主、1301 窗口管理器、1408 清单清理、1601 主脚本、1602 能力模型、1606 应用配置、1607 开窗、1608 `allow`；0303 插件 SDK 的值与同步函数（宿主值面 ABI、Rust SDK、两种登记方式）；0304 不透明句柄、私有槽、外部内存记账与 worker 上下文释放；0305 零拷贝缓冲（沙箱内分配、借用、pin）；0306 异步 Promise/future/spawn_blocking；1302 宿主服务 ABI、调用者身份与窗口原语；1603 页面/worker 的 `web0:window`/`web0:app` 内置模块与能力裁剪；0308 回调、资源方法与跨线程通道。
- 构建键 `161.0.8207.0-aarch64-apple-darwin-9b9d4e316b28`；只有 macOS 客户端目标。客户端是 `engine/out/<build_key>/web0.app`。
- 入口只有一个：启动脚本 `.js`/`.mjs`。没有参数时找当前目录、再找可执行文件旁的 `main.js`；都没有就退出 `2`。入口目录就是站点 `app://localhost/` 的根，入口之后的参数进 `arg_li`。
- JS 只走 ESM 导入，没有全局 `web0`：启动脚本 `import { open } from 'web0:window'`、`import { name, loadPlugin, allow, arg_li } from 'web0:app'`。页面侧的内置模块还没接（1603）。
- 插件由启动脚本 `loadPlugin([...])` 在第一个窗口之前加载；没有 `client.json`，也没有 `--config`。
- 测试现状：`./test.sh` 是 73 个 bun + 198 个 cargo；`clippy`、`gn check //web0:web0_client`、`bun patch.js --check`、三个 issue 校验都是 0 错误。1602 的端到端 11 个用例（权限、拒绝、导航、外部协议、错误页、远程授权）在测试模式全过；`web0_plugin_host_test` 通过。

## 2. 待办（按顺序）

1. **0309 插件开发台**：构建、JSDoc 存根、热重建与真实 V8 的三层测试；1303 需要它。
2. **1303 `web0:window`**：`open` 之外的移动、形态、关闭、边界、事件与页面 `self()`（依赖 0308/0309/1603）。
3. **0307 快速调用**：V8 Fast API 与强制断言，可与 1303 并行收尾。：把窗口管理器与「投到 UI 线程执行」经 C ABI 暴露给 Rust 插件，全部异步；主脚本、页面、worker 的调用者身份由宿主填。1602 的 `WindowCaller`、`OpenWindowOptions.caller_cap` 与 `WindowManager::Allow` 已经等着接。
4. **1603 页面侧内置模块**：`web0:window`、`web0:app` 现在只给主脚本；页面与 worker 的 `import` 还没接。按能力裁剪导出，跨源子 frame/fenced frame 拒绝，不做全局。
5. **1303 `web0:window`**：`open` 之外的 `move`、`drag`、`shapeSet`、`set`、`close`、`bounds`、`minimize`、`maximize`、`restore`、`focus`、`show`、`title`、事件与页面 `self()`；桌面端的能力裁剪。
6. **1604 启动与生命周期**：`before_quit`、`window_all_closed`、`keepAlive`、`new_window`、无响应与退出顺序；移动端 `load`。
7. **1605 性能规则与度量**：移动合并、事件边沿、批量 `set`、导入成本，数字进 1202。
8. 之后是 0307–0309、1304–1306 的跨平台形态与演示、各平台卡（0801/0901/1001–1004/1101–1104）、脚手架 1401/1404–1407、发布 1201–1204、1501/1502/1504/1506。

## 3. 已经定下的设计（不要再改）

- 入口只能是启动脚本；页面不是命令行入口。站点根是入口文件所在目录。
- 用 `import`，不挂全局：不写 `globalThis.web0`，也不写 `window.web0`。启动脚本与页面拿的是 `web0:window`、`web0:app` 的命名空间。
- 命名禁止英文复数：API 是 `loadPlugin`，不是 `plugins`；列表参数/返回值用 `_li` 结尾（`arg_li`、`plugin_li`、`name_li`）。
- 权限规则由 `allow(origin, name_li)` 建立，第一次建窗前编译成只读快照并冻结；隐式规则是 `app://localhost` → `plugin:*`。
- 窗口形态、透明、置顶、穿透、移动都在启动脚本/页面的显式调用里；透明不等于透传；拖拽用 pointer 事件加 `move`，不用 `-webkit-app-region`。
- 页面入口、`client.json`、`--config`、`web0_conf` 都不要再加回来。

## 4. 已知遗留与坑

- 页面与 worker 的 `web0:window` / `web0:app` 还不能 `import`（1603）；当前只有主脚本的合成模块。
- `name` 只改窗口标题缺省值与菜单栏；`navigator.userAgent` 的 `web0/0.1.0` 在渲染器预热时已定，启动脚本改不到，要换 UA 用 `--user-agent`。
- `MoveTo`、`SetIgnoreMouse`、`StartDrag` 的原生实现与能力表在 1301，但还没有 JS 入口；1302/1303 接。
- 0302 的 worker `PluginContext` 仍持有强 `Global<Context>`，弱回调不会触发，等 0304；`app://` worker 的 `postMessage` 还有 0205 的遗留。
- 插件登记表只在 browser 进程加载，当前单进程可用；多进程布局要各 renderer 有只读表。
- 0302 第二轮审查还剩 P2 级的产品边界问题，记在卡片里；void 返回、`TypeError`、BigInt、fenced frame、模块临时名、`argc`/`type_id`、DataPipe 与示例 ABI 已修。
- 窗口事件已从原生窗口派发到 `WindowManager`，订阅者还没接（1302）。
- 1602 的消费侧已完成：`web0_cap`、`WindowManager::Allow`、`OpenWindowOptions.caller_cap`、导航去向、窗口分类与 `security.*`。身份的生产侧（`web0_pl_caller_t` 与 SDK 填写）在 1302，页面侧入口在 1603；在这两张卡接上之前，`Allow` 的页面分支只有在 C++ 测试里才走得到。
- 只有 `app://localhost` 能进透明、置顶、无边框或全屏的应用窗口；`allow('*', ...)` 只给权限与模块导入，不给特权形态。错误页按窗口记下的 URL 放行，别的 `data:` 不放行。
- 测试窗口可能出现在用户桌上；用例要短、要收尾，不激活到前台，不抓全屏。

## 5. 接手命令

```sh
./test.sh
./sh/clippy.sh
engine/src/buildtools/mac/gn check engine/out/<build_key> //web0:web0_client
bun patch.js --check
bun tool/issuePlanCheck.js && bun tool/issueRefCheck.js && bun tool/featureMatrixCheck.js
bun script/build.js
bun x mdt                 # 仓库根与每个 crate 目录各一次
```
